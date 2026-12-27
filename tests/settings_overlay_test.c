#define _POSIX_C_SOURCE 200809L

#include "support/test_environment.h"
#include "diorama_layer_editor.h"
#include "host_clock_stub.h"
#include "action/action_bg_tuner.h"
#include "present/display_geometry.h"
#include "app/input_map.h"
#include "host/host_display_status.h"
#include "host/touch_controls.h"
#include "render/render_capabilities.h"
#include "app/settings.h"
#include "randomizer/randomizer.h"
#include "settings_overlay/settings_overlay.h"
#include "settings_overlay/settings_overlay_internal.h"
#include "settings_overlay/regional/regional_menu.h"
#include "settings_overlay/settings_overlay_artwork.h"
#include "settings_overlay/settings_overlay_localization.h"
#include "settings_overlay/touch/touch_model.h"
#include "settings_overlay/layers/layer_localization.h"
#include "localization/interface_text.h"
#include "app/performance_overlay.h"
#include "platform/sdl/render_sdl_internal.h"
#include "sim/town/sim_town_terrain.h"
#ifdef AR_OVERLAY_UI_FONT
#include "platform/sdl/text_rasterizer_sdl.h"
#include "host/font_resources.h"
#include "localization/unicode_grapheme.h"
static ArHostFontResources s_font_store;
#endif

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

uint8 g_ram[0x20000];
/* kSettingCat_Graphics's GpuShadersActive() availability gate reads this
 * (host_video.c's real runtime state); this harness has no renderer, so it's
 * never actually true here. */
bool g_gpu_shaders_active;
SDL_Window *g_window;
ArRenderDevice g_render_device;
/* W4-2: present.c owns the real value (latched when a renderer rejects the rim
 * mask blend mode); stubbed true here so the row's availability is exercised. */
bool Present_SimRimMaskSupported(void) { return true; }
bool Present_EffectRendererSupported(void) { return true; }
/* Host-side diorama geometry rebind; no renderer in this harness. */
void Diorama_OnModeChanged(void) {}
static int s_failures;
static int s_action_calls;
static const SettingDesc *s_action_desc;
static int s_inspector_info_calls;
static bool s_fake_manual_available = true;

static bool FakeManualAvailable(void) { return s_fake_manual_available; }

static const SettingsOverlayManualHooks kFakeManualHooks = {
    .available = FakeManualAvailable,
};

#define CHECK(expr)                                                                                \
  do {                                                                                             \
    if (!(expr)) {                                                                                 \
      fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #expr);                     \
      s_failures++;                                                                                \
    }                                                                                              \
  } while (0)

static bool ActionObserved(const SettingDesc *desc) {
  s_action_calls++;
  s_action_desc = desc;
  return true;
}

static void InspectorInfo(char *buffer, size_t buffer_size) {
  s_inspector_info_calls++;
  snprintf(buffer, buffer_size,
           "SCENE Fillmore sim  $18/$19 $00/$01\n"
           "GF $1234  HOST 5678  PAUSE MENU\n"
           "CAM $0080,$0040  MAP 512X512\n"
           "PPU MODE 1  MAIN $17 SUB $00\n"
           "MUSIC Fillmore  SONG $01 AUTH");
}

/* The overlay's nav column lists SECTIONS and each section has a tab bar, so
 * these walk to a named destination instead of counting keypresses — the old
 * "press Down four times" style broke every time a row landed above the one
 * under test. */
enum {
  kSection_Save = 0,
  kSection_Video,
  kSection_Action3D,
  kSection_Town3D,
  kSection_Audio,
  kSection_Controls,
  kSection_Localization,
  kSection_Regional,
  kSection_Cheats,
  /* The in-game manual: a player-facing section, so it sits ahead of System's
   * host commands. */
  kSection_Manual,
  kSection_System,
  /* Developer-only until a seeded run has been played end to end, so it sits
   * with Layers rather than among the player sections. */
  kSection_Randomizer,
  /* Developer-only, so it is present in the nav column only while
   * show_debug_settings is on. Last on purpose: every section above keeps the
   * same ordinal whether it is shown or hidden. */
  kSection_Layers,
};
/* Sections a player sees, and the total with developer tools revealed. Named so
 * the assertions below say which one they mean rather than repeating an enum
 * arithmetic expression that reads the same for both. */
enum {
  /* The first hidden section marks the end of the player-visible run; both
   * sections past it are debug-gated. */
  kPlayerSectionCount = kSection_Randomizer,
  kDebugSectionCount = kSection_Layers + 1,
  kPlayerSectionCountWithoutManual = kPlayerSectionCount - 1,
  kSystemVisibleOrdinalWithoutManual = kSection_System - 1,
};

/* Call from the nav column (not inside a submenu). */
static void NavToSection(int target) {
  for (int guard = 0; guard < 24; guard++) {
    int selected = -1;
    CHECK(SettingsOverlay_GetNavigationState(&selected, NULL, NULL, NULL));
    if (selected == target) return;
    CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  }
  CHECK(!"section not reachable");
}

/* A build with no staged PDF must not advertise a dead Manual destination.
 * Exercise this through the same availability hook installed by game_session.c, including
 * both directions around the hole so section movement cannot land on it. */
static void CheckManualSectionAvailability(void) {
  g_settings.show_debug_settings = false;
  SettingsOverlay_Refresh();
  s_fake_manual_available = true;
  SettingsOverlay_Refresh();

  int selected = -1;
  int total = -1;
  CHECK(SettingsOverlay_GetNavigationState(&selected, NULL, NULL, &total));
  CHECK(total == kPlayerSectionCount);

  NavToSection(kSection_Save);
  s_fake_manual_available = false;
  SettingsOverlay_Refresh();
  CHECK(SettingsOverlay_GetNavigationState(&selected, NULL, NULL, &total));
  CHECK(selected == kSection_Save);
  CHECK(total == kPlayerSectionCountWithoutManual);
  NavToSection(kSection_Cheats);

  /* Manual can disappear between Cheats and System. System still wraps
   * directly to Saves and back with developer sections hidden. */
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  CHECK(SettingsOverlay_GetNavigationState(&selected, NULL, NULL, NULL));
  CHECK(selected == kSystemVisibleOrdinalWithoutManual);
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  CHECK(SettingsOverlay_GetNavigationState(&selected, NULL, NULL, NULL));
  CHECK(selected == kSection_Save);
  CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
  CHECK(SettingsOverlay_GetNavigationState(&selected, NULL, NULL, NULL));
  CHECK(selected == kSystemVisibleOrdinalWithoutManual);
  s_fake_manual_available = true;
  SettingsOverlay_Refresh();
  CHECK(SettingsOverlay_GetNavigationState(&selected, NULL, NULL, &total));
  CHECK(selected == kSection_System);
  CHECK(total == kPlayerSectionCount);
  CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
  CHECK(SettingsOverlay_GetNavigationState(&selected, NULL, NULL, NULL));
  CHECK(selected == kSection_Manual);

  /* Restore the fixture state expected by the exhaustive menu checks below. */
  g_settings.show_debug_settings = true;
  SettingsOverlay_Refresh();
  NavToSection(kSection_Video);
}

/* Tabs are remembered per section, so step forward (wrapping) until the
 * wanted one is active rather than assuming we start at zero. */
static void NavToTab(int target) {
  for (int guard = 0; guard < 12; guard++) {
    int active = -1;
    CHECK(SettingsOverlay_GetTabState(&active, NULL));
    if (active == target) return;
    /* ']' is the layout-independent next-tab key; the primary L/R keys follow
     * the player's own SNES bindings and are exercised separately below. */
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHTBRACKET, true, false));
  }
  CHECK(!"tab not reachable");
}

static void RowToKey(const char *key) {
  for (int guard = 0; guard < 80; guard++) {
    if (!strcmp(SettingsOverlay_SelectedKey(), key)) return;
    CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  }
  fprintf(stderr, "Cannot reach '%s' from '%s' (debug %d)\n",
          key, SettingsOverlay_SelectedKey(), g_settings.show_debug_settings);
  CHECK(!"row not reachable");
}

static int s_window_mode_changes;

static void ObserveWindowMode(const SettingDesc *desc, SettingChangeResult result) {
  if (desc->field != &g_settings.window_mode) return;
  ++s_window_mode_changes;
  CHECK(result == kSettingChange_Applied);
  CHECK(g_settings.window_mode == kWindowMode_Windowed);
}

static void TestSessionWindowModeMenu(const char *settings_path) {
  Test_SetEnv("AR_SESSION_WINDOW_MODE", "Borderless", 1);
  Settings_InitWithFile(settings_path);
  Settings_SetChangeObserver(ObserveWindowMode);
  s_window_mode_changes = 0;

  SettingsOverlay_Open();
  NavToSection(kSection_Video);
  NavToTab(0);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  RowToKey("window_mode");
  const SettingDesc *mode = Settings_Find("window_mode");
  char label[64];
  SettingsOverlay_LocalizedValue(kArUiLocale_English, mode, label, sizeof(label));
  CHECK(!strcmp(label, "Borderless"));

  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  CHECK(s_window_mode_changes == 1);
  SettingsOverlay_LocalizedValue(kArUiLocale_English, mode, label, sizeof(label));
  CHECK(!strcmp(label, "Windowed"));

  SettingsOverlay_Close();
  Settings_SetChangeObserver(NULL);
  Test_UnsetEnv("AR_SESSION_WINDOW_MODE");
  remove(settings_path);
  Settings_Init();
}

static void TestSkyboxChoices(void) {
  const SettingDesc *sky = Settings_Find("diorama_skybox");
  const SettingDesc *debug = Settings_Find("show_debug_settings");
  long choices[kDioramaSky_Count];
  RowToKey("diorama_skybox");
  CHECK(OverlayTouch_EnumValues(sky, choices, kDioramaSky_Count) == 3);
  CHECK(choices[2] == kDioramaSky_Both);
  CHECK(strstr(SettingsOverlay_LocalizedHelp(kArUiLocale_English, sky), "Plane + skybox"));
  OverlayTouch_SetValue(sky, kDioramaSky_Both);
  OverlayTouch_SetValue(debug, 0);
  CHECK(g_settings.diorama_skybox == kDioramaSky_Both);
  CHECK(OverlayTouch_EnumValues(sky, choices, kDioramaSky_Count) == 2);
  CHECK(choices[0] == kDioramaSky_Off && choices[1] == kDioramaSky_Only);
  CHECK(!strstr(SettingsOverlay_LocalizedHelp(kArUiLocale_English, sky), "Plane + skybox"));
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.diorama_skybox == kDioramaSky_Off);
  char label[64];
  SettingsOverlay_LocalizedValue(kArUiLocale_English, sky, label, sizeof(label));
  CHECK(!strcmp(label, "Plane") && Settings_DioramaUsesBackdrop());
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  CHECK(g_settings.diorama_skybox == kDioramaSky_Only && !Settings_DioramaUsesBackdrop());
  SettingsOverlay_LocalizedValue(kArUiLocale_English, sky, label, sizeof(label));
  CHECK(!strcmp(label, "Skybox"));
  OverlayTouch_SetValue(sky, kDioramaSky_Both);
  CHECK(g_settings.diorama_skybox == kDioramaSky_Only);
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.diorama_skybox == kDioramaSky_Off);
  OverlayTouch_SetValue(debug, 1);
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  CHECK(g_settings.diorama_skybox == kDioramaSky_Both);
}

static void TestCompletionToggle(const char *settings_path) {
  const char *protected_keys[] = {
    "diorama_mode", "diorama_skybox", "diorama_shoebox",
    "death_heim_completion_world", "death_heim_completion_feathers",
    "death_heim_completion_sun_glints",
  };
  long previous[sizeof(protected_keys) / sizeof(protected_keys[0])];
  for (size_t i = 0; i < sizeof(previous) / sizeof(previous[0]); i++)
    CHECK(Settings_GetLong(Settings_Find(protected_keys[i]), &previous[i]));
  CHECK(Settings_SetLong(Settings_Find("diorama_mode"), 1) >= kSettingChange_Unchanged);
  CHECK(Settings_SetLong(Settings_Find("diorama_shoebox"), 1) >= kSettingChange_Unchanged);
  CHECK(Settings_SetLong(Settings_Find("death_heim_completion_world"), 1) >=
        kSettingChange_Unchanged);
  /* Individual effects keep their values while the scene switch hides them. */
  CHECK(Settings_SetLong(Settings_Find("death_heim_completion_feathers"), 0) >=
        kSettingChange_Unchanged);
  CHECK(Settings_SetLong(Settings_Find("death_heim_completion_sun_glints"), 0) >=
        kSettingChange_Unchanged);
  NavToSection(kSection_Action3D);
  CHECK(!strcmp(OverlayTouch_SectionTitle(), "Action"));
  int tabs = 0;
  CHECK(SettingsOverlay_GetTabState(NULL, &tabs) && tabs == 3);
  NavToTab(1);
  OverlayTouchRow effect;
  CHECK(OverlayTouch_RowAt(0, &effect) && effect.desc == Settings_Find("action_environmental_effects"));
  NavToTab(0);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  TestSkyboxChoices();
  for (int skybox = kDioramaSky_Off; skybox < kDioramaSky_Count; skybox++) {
    CHECK(Settings_SetLong(Settings_Find("diorama_skybox"), skybox) >=
          kSettingChange_Unchanged);
    RowToKey("death_heim_completion_world");
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    CHECK(!g_settings.death_heim_completion_world);
    CHECK(!Settings_IsMenuVisible(Settings_Find("death_heim_completion_feathers")));
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    CHECK(g_settings.death_heim_completion_world);
    CHECK(Settings_IsMenuVisible(Settings_Find("death_heim_completion_feathers")));
    RowToKey("death_heim_completion_feathers");
    CHECK(Settings_Load(settings_path));
    CHECK(g_settings.diorama_skybox == skybox && g_settings.diorama_shoebox);
    CHECK(!g_settings.death_heim_completion_feathers);
    CHECK(!g_settings.death_heim_completion_sun_glints);
  }
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  for (size_t i = 0; i < sizeof(previous) / sizeof(previous[0]); i++)
    CHECK(Settings_SetLong(Settings_Find(protected_keys[i]), previous[i]) >=
          kSettingChange_Unchanged);
  SettingsOverlay_Refresh();
}

static ActRaiserRegionalRulesView s_fake_region;
static bool s_fake_region_active;
static unsigned s_region_edits;
static bool FakeRegionalView(ActRaiserRegionalRulesView *out) {
  if (!s_fake_region_active) return false;
  *out = s_fake_region;
  CHECK(ArRegionalProfiles_Describe(&out->requested, out->profiles));
  CHECK(ArRegionalProfiles_Describe(&out->effective, out->active_profiles));
  CHECK(ArRegionalProfiles_Changes(&out->requested, &out->effective, &out->pending_groups));
  s_fake_region = *out;
  return true;
}
static ActRaiserRegionalEditResult FakeRegionalEdit(const ActRaiserRegionalRulesView *view,
                                                    ArRegionalProfileGroup group,
                                                    ArRegionalSource source) {
  if (view->revision != s_fake_region.revision) return kActRaiserRegionalEdit_Stale;
  if (!s_fake_region.editable) return kActRaiserRegionalEdit_Locked;
  ++s_region_edits;
  CHECK(!memcmp(view->campaign, s_fake_region.campaign, 16));
  if ((group == kArRegionalProfile_Population || group == kArRegionalProfile_Gameplay) &&
      source == kArRegionalSource_Japan) {
    s_fake_region.population_pending = s_fake_region.pending_profile = true;
    s_fake_region.pending_profile_group = group;
    s_fake_region.pending_population = source;
    return kActRaiserRegionalEdit_Deferred;
  }
  CHECK(
      ArRegionalProfiles_Expand(&s_fake_region.requested, group, source, &s_fake_region.requested));
  ActRaiserRegionalSettings_DescribeChoices(&s_fake_region.requested, &s_fake_region.effective,
                                            s_fake_region.choices);
  s_fake_region.population_pending = false;
  ++s_fake_region.revision;
  return kActRaiserRegionalEdit_Applied;
}
static ActRaiserRegionalEditResult FakeDifficultyEdit(const ActRaiserRegionalRulesView *view,
                                                      ArRegionalDifficultyChoice choice) {
  CHECK(view->revision == s_fake_region.revision &&
        (unsigned)choice < kArRegionalDifficultyChoice_Count);
  CHECK(ArRegionalDifficulty_Select(choice, &s_fake_region.requested.difficulty));
  ++s_region_edits;
  ++s_fake_region.revision;
  return kActRaiserRegionalEdit_Applied;
}
static ActRaiserRegionalEditResult FakeRegionalPreview(const ActRaiserRegionalRulesView *view,
                                                       ArRegionalProfileGroup group,
                                                       ArRegionalSource source,
                                                       ActRaiserRegionalEditImpact *out) {
  if (view->revision != s_fake_region.revision) return kActRaiserRegionalEdit_Stale;
  if (!s_fake_region.editable) return kActRaiserRegionalEdit_Locked;
  ArRegionalRules next;
  CHECK(ArRegionalProfiles_Expand(&s_fake_region.requested, group, source, &next));
  uint16_t changes = 0;
  CHECK(ArRegionalProfiles_Changes(&s_fake_region.requested, &next, &changes));
  *out = (ActRaiserRegionalEditImpact){0};
  if (!view->new_game && changes) {
    out->towns = ArRegionalProfiles_TownImpact(group);
    // Match the fixture's US effective support; the runtime tests verify actual values.
    if (out->towns == kArRegionalTownImpact_Redevelopment && source != kArRegionalSource_Japan)
      out->towns = kArRegionalTownImpact_Future;
    out->estimated_history =
        (group == kArRegionalProfile_Lairs || group == kArRegionalProfile_Resources) &&
        (view->lair_history_estimated || view->lair_reload_estimated);
  }
  return kActRaiserRegionalEdit_Applied;
}

static void AcceptRegionalWarning(void) {
  CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
}

/* UI fixture only: copies the selected row's display state. Narrow policy
 * writes and unchanged neighboring fields are verified in the runtime tests. */
static ActRaiserRegionalEditResult FakeSettingEdit(const ActRaiserRegionalRulesView *view,
                                                   ActRaiserRegionalSettingGroup setting,
                                                   ArRegionalSource source) {
  if (view->revision != s_fake_region.revision) return kActRaiserRegionalEdit_Stale;
  if (!s_fake_region.editable) return kActRaiserRegionalEdit_Locked;
  ++s_region_edits;
  if (setting == kActRaiserRegionalSetting_Population && source == kArRegionalSource_Japan) {
    s_fake_region.population_pending = true;
    s_fake_region.pending_profile = false;
    s_fake_region.pending_population = source;
    return kActRaiserRegionalEdit_Deferred;
  }
  s_fake_region.population_pending = false;
  if (setting == kActRaiserRegionalSetting_ActorArt)
    for (unsigned i = 0; i < kArRegionalActorArtwork_Count; ++i)
      s_fake_region.requested.actor_artwork.source[i] = source;
  s_fake_region.choices[setting].source = source;
  s_fake_region.choices[setting].pending = source != s_fake_region.choices[setting].active_source;
  ++s_fake_region.revision;
  return kActRaiserRegionalEdit_Applied;
}
static ActRaiserRegionalEditResult FakeSettingPreview(const ActRaiserRegionalRulesView *view,
                                                      ActRaiserRegionalSettingGroup setting,
                                                      ArRegionalSource source,
                                                      ActRaiserRegionalEditImpact *out) {
  if (view->revision != s_fake_region.revision) return kActRaiserRegionalEdit_Stale;
  if (!s_fake_region.editable) return kActRaiserRegionalEdit_Locked;
  *out = (ActRaiserRegionalEditImpact){0};
  if (view->new_game || view->choices[setting].source == source)
    return kActRaiserRegionalEdit_Unchanged;
  for (unsigned i = 0; i < OverlayRegionMenu_Count(kOverlayRegionPage_Towns); ++i) {
    const OverlayRegionRow *row = OverlayRegionMenu_Row(kOverlayRegionPage_Towns, i);
    if (row->kind != kOverlayRegionRow_Setting || row->setting != setting) continue;
    if (setting != kActRaiserRegionalSetting_TownStatus &&
        setting != kActRaiserRegionalSetting_Arrival &&
        setting != kActRaiserRegionalSetting_CompassReturn)
      out->towns =
          setting == kActRaiserRegionalSetting_Population && source == kArRegionalSource_Japan
              ? kArRegionalTownImpact_Redevelopment
              : kArRegionalTownImpact_Future;
  }
  out->estimated_history = (setting == kActRaiserRegionalSetting_LairReserves ||
                            setting == kActRaiserRegionalSetting_LairReloads ||
                            setting == kActRaiserRegionalSetting_HouseCredit ||
                            setting == kActRaiserRegionalSetting_ScoreFeedback) &&
                           (view->lair_history_estimated || view->lair_reload_estimated);
  return kActRaiserRegionalEdit_Applied;
}

static void CheckRegionalControls(SDL_Renderer *renderer, SDL_Surface *surface) {
  SettingsOverlay_Close();
  SettingsOverlay_Open();
  const Settings before = g_settings;
  const SettingsOverlayRegionalHooks hooks = {.copy = FakeRegionalView,
                                              .request = FakeRegionalEdit,
                                              .difficulty = FakeDifficultyEdit,
                                              .preview = FakeRegionalPreview,
                                              .setting = FakeSettingEdit,
                                              .preview_setting = FakeSettingPreview};
  SettingsOverlay_SetRegionalHooks(&hooks);
  NavToSection(kSection_Regional);
  NavToTab(kOverlayRegionPage_Presets);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "regional_no_campaign"));
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false) && !s_region_edits);
  s_fake_region_active = true;
  s_fake_region = (ActRaiserRegionalRulesView){.revision = 7,
                                               .editable = true,
                                               .lair_history_ready = true,
                                               .lair_reload_ready = true,
                                               .campaign = {42}};
  SettingsOverlay_Refresh();
  // Preset arrows select a candidate only; Confirm opens a cancel-default
  // review even for non-destructive presets. Palette browsing never applies.
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false) && !s_region_edits);
  int preset_tab = -1;
  CHECK(SettingsOverlay_GetTabState(&preset_tab, NULL) && preset_tab == kOverlayRegionPage_Presets);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false) && !s_region_edits);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false) && !s_region_edits); // Cancel.
  CHECK(SettingsOverlay_IsOpen());
  CHECK(SettingsOverlay_GetTabState(&preset_tab, NULL) && preset_tab == kOverlayRegionPage_Presets);
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "regional_profile_gameplay"));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false) && !s_region_edits);
  AcceptRegionalWarning();
  CHECK(s_region_edits == 1 && s_fake_region.population_pending &&
        !s_fake_region.requested.retry_score);
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false) && s_region_edits == 1);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false) && s_region_edits == 1);
  AcceptRegionalWarning();
  CHECK(s_region_edits == 2);
  CHECK(!s_fake_region.population_pending);
  // Every row is directly reachable from a tab; no nested page state survives Back.
  for (unsigned page = 0; page < kOverlayRegionPage_Count; ++page) {
    NavToTab(page);
    for (unsigned i = 0; i < OverlayRegionMenu_Count(page); ++i) {
      const OverlayRegionRow *row = OverlayRegionMenu_Row(page, i);
      RowToKey(row->key);
      const unsigned edits = s_region_edits;
      ActRaiserRegionalEditImpact impact = {0};
      if (row->kind == kOverlayRegionRow_Preset) {
        const ArRegionalSource current = OverlayRegionMenu_RowSource(&s_fake_region, row, false);
        FakeRegionalPreview(&s_fake_region, row->group,
                            current == kArRegionalSource_Count ? 0 : (current + 1) % 3, &impact);
      } else if (row->kind == kOverlayRegionRow_Setting) {
        const ArRegionalSource current = OverlayRegionMenu_RowSource(&s_fake_region, row, false);
        FakeSettingPreview(&s_fake_region, row->setting,
                           current == kArRegionalSource_Count ? 0
                           : row->binary                      ? (current == 1 ? 0 : 1)
                                                              : (current + 1) % 3,
                           &impact);
      }
      CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
      if (row->kind == kOverlayRegionRow_Preset) {
        CHECK(s_region_edits == edits);
        CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
        CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
        CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
        AcceptRegionalWarning();
      } else if (impact.towns || impact.estimated_history) {
        CHECK(s_region_edits == edits);
        CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false) && SettingsOverlay_IsOpen());
        CHECK(!strcmp(SettingsOverlay_SelectedKey(), row->key));
        CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
        AcceptRegionalWarning();
      }
      CHECK(s_region_edits == edits + 1);
    }
  }
  CHECK(!memcmp(&before, &g_settings, sizeof(before)));
  CHECK(SettingsOverlay_TakeDecisionResult() == kOverlayDecision_None);
  // Stale acceptance cannot edit a different revision.
  NavToTab(kOverlayRegionPage_Towns);
  RowToKey("regional_development");
  unsigned edits = s_region_edits;
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false) && s_region_edits == edits);
  ++s_fake_region.revision;
  AcceptRegionalWarning();
  CHECK(s_region_edits == edits);
  // Reset uses the same warning path. Closing while warned cancels the edit.
  CHECK(SettingsOverlay_HandleKey(SDLK_A, true, false));
  SettingsOverlay_Close();
  CHECK(s_region_edits == edits && SettingsOverlay_TakeDecisionResult() == kOverlayDecision_None);
  SettingsOverlay_Open();
  NavToSection(kSection_Regional);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  s_fake_region.editable = false;
  SettingsOverlay_Refresh();
  for (unsigned page = 0; page < kOverlayRegionPage_Count; ++page) {
    NavToTab(page);
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false) && s_region_edits == edits);
  }
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false)); // Back exits the tab, not a hidden group.
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  int selected = -1;
  CHECK(SettingsOverlay_GetNavigationState(&selected, NULL, NULL, NULL) &&
        selected == kSection_Cheats);
  s_fake_region.editable = true;
  SettingsOverlay_Close();
  SettingsOverlay_Open();
  // Regional selection must not change the common footer/panel geometry.
  int ordinary_visible = 0, regional_visible = 0;
  if (renderer && surface) {
    NavToSection(kSection_Video);
    SettingsOverlay_Render((ArRenderRectI){0, 0, surface->w, surface->h});
    CHECK(SettingsOverlay_GetNavigationState(NULL, NULL, &ordinary_visible, NULL));
  }
  NavToSection(kSection_Regional);
  if (renderer && surface) {
    SettingsOverlay_Render((ArRenderRectI){0, 0, surface->w, surface->h});
    CHECK(SettingsOverlay_GetNavigationState(NULL, NULL, &regional_visible, NULL));
    CHECK(ordinary_visible == regional_visible);
  }
  const char *page_text = getenv("AR_OVERLAY_REGIONAL_PAGE_PREVIEW");
  unsigned page = page_text ? (unsigned)atoi(page_text) : 0;
  if (page >= kOverlayRegionPage_Count) page = 0;
  NavToTab(page);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  const char *preview_row = getenv("AR_OVERLAY_REGIONAL_ROW_PREVIEW");
  if (preview_row && preview_row[0]) RowToKey(preview_row);
  if (renderer && surface)
    for (int locale = 0; locale < kArUiLocale_Count; ++locale) {
      g_settings.interface_language = locale;
      SDL_SetRenderDrawColor(renderer, 32, 24, 16, 255);
      CHECK(SDL_RenderClear(renderer));
      SettingsOverlay_Render((ArRenderRectI){0, 0, surface->w, surface->h});
      CHECK(SDL_RenderPresent(renderer));
      const char *preview = getenv("AR_OVERLAY_REGIONAL_TEST_BMP");
      if (preview && preview[0]) {
        char path[1024];
        const int n =
            snprintf(path, sizeof(path), "%s-%s.bmp", preview, ArUiCatalog_LocaleTag(locale));
        CHECK(n > 0 && (size_t)n < sizeof(path));
        if (n > 0 && (size_t)n < sizeof(path)) CHECK(SDL_SaveBMP(surface, path));
      }
      const char *key = SettingsOverlay_SelectedKey();
      const unsigned edits_before = s_region_edits;
      int tab_before = -1, tab_after = -1;
      CHECK(SettingsOverlay_GetTabState(&tab_before, NULL));
      CHECK(SettingsOverlay_HandleKey(SDLK_F3, true, false));
      CHECK(SDL_RenderClear(renderer));
      SettingsOverlay_Render((ArRenderRectI){0, 0, surface->w, surface->h});
      CHECK(SDL_RenderPresent(renderer));
      if (preview && *preview) {
        char path[1024];
        const int n = snprintf(path, sizeof(path), "%s-details-%s.bmp", preview,
                               ArUiCatalog_LocaleTag(locale));
        CHECK(n > 0 && (size_t)n < sizeof(path));
        if (n > 0 && (size_t)n < sizeof(path)) CHECK(SDL_SaveBMP(surface, path));
      }
      CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
      CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
      CHECK(SettingsOverlay_HandleKey(SDLK_RIGHTBRACKET, true, false));
      CHECK(SettingsOverlay_HandleKey(SDLK_A, true, false)); // Reset is inert in Details.
      CHECK(SettingsOverlay_GetTabState(&tab_after, NULL) && tab_after == tab_before);
      CHECK(!strcmp(SettingsOverlay_SelectedKey(), key) && s_region_edits == edits_before);
      CHECK(SettingsOverlay_TakeDecisionResult() == kOverlayDecision_None);
      CHECK(SettingsOverlay_HandleKey(SDLK_ESCAPE, true, false));
      CHECK(SettingsOverlay_IsOpen() && !strcmp(SettingsOverlay_SelectedKey(), key));
      // The player's bound X button opens the same read-only view as F3.
      const SDL_Keycode details_key = SDL_GetKeyFromScancode(
          INPUT_BIND_CODE(g_settings.input_bind[kInputClass_Keyboard][kInputAction_X]),
          SDL_KMOD_NONE, false);
      CHECK(SettingsOverlay_HandleKey(details_key, true, false));
      CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
      CHECK(!strcmp(SettingsOverlay_SelectedKey(), key));
      CHECK(SettingsOverlay_HandleKey(SDLK_RETURN, true, false));
      CHECK(SettingsOverlay_IsOpen() && s_region_edits == edits_before);
      // Closing the overlay cannot leave the reader intercepting the next visit.
      CHECK(SettingsOverlay_HandleKey(SDLK_F3, true, false));
      SettingsOverlay_Close();
      SettingsOverlay_Open();
      CHECK(SettingsOverlay_HandleKey(SDLK_RETURN, true, false));
      RowToKey(key);
      CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
      CHECK(strcmp(SettingsOverlay_SelectedKey(), key) != 0);
      RowToKey(key);
      CHECK(s_region_edits == edits_before);
    }
  g_settings.interface_language = before.interface_language;
  // Full-description and confirmation budgets in every shipped language.
  for (unsigned p = 0; p < kOverlayRegionPage_Count; ++p)
    for (unsigned r = 0; r < OverlayRegionMenu_Count(p); ++r)
      for (unsigned locale = 0; locale < kArUiLocale_Count; ++locale)
        for (unsigned pending = 0; pending < 2; ++pending) {
          ActRaiserRegionalRulesView display = s_fake_region;
          display.population_pending = display.pending_profile = pending != 0;
          display.pending_profile_group = kArRegionalProfile_Gameplay;
          display.pending_population = 1;
          display.pending_groups = (1u << kArRegionalProfile_GroupCount) - 1;
          const OverlayRegionRow *row = OverlayRegionMenu_Row(p, r);
          char help[2048];
          CHECK(OverlayRegionMenu_Description(locale, &display, row, help, sizeof(help)));
          // Impact leads both views and fits within two compact-footer lines.
          const char *mechanics = strchr(help, '\n');
          CHECK(mechanics && mechanics > help && !strchr(help, '{'));
          size_t used = 0, length = mechanics ? (size_t)(mechanics - help) : strlen(help);
          for (unsigned line = 0; line < 2 && used < length; ++line) {
            ArInterfaceTextLine slice;
            CHECK(ArInterfaceText_WrapLine(help + used, length - used, 70,
                                           kArInterfaceTextMaximumBytes, &slice));
            CHECK(slice.consumed);
            used += slice.consumed;
          }
          if (used < length)
            fprintf(stderr, "regional impact overflow %s locale=%u\n", row->key, locale);
          CHECK(used == length);
          // Mechanics and caveats may scroll in Details; they need not fit the footer.
          used = 0;
          length = strlen(help);
          for (unsigned line = 0; line < 40 && used < length; ++line) {
            ArInterfaceTextLine slice;
            CHECK(ArInterfaceText_WrapLine(help + used, length - used, 70,
                                           kArInterfaceTextMaximumBytes, &slice));
            CHECK(slice.consumed);
            used += slice.consumed;
          }
          CHECK(used == length);
          const char *impact = OverlayRegionMenu_ImpactLabel(locale, &display, row);
          CHECK(impact && *impact && !strstr(impact, "overlay.region."));
          for (unsigned kind = kArRegionalTownImpact_Future;
               kind <= kArRegionalTownImpact_Redevelopment; ++kind) {
            const ActRaiserRegionalEditImpact warning = {.towns = kind, .estimated_history = true};
            CHECK(
                row->kind == kOverlayRegionRow_Preset
                    ? OverlayRegionMenu_PresetWarning(locale, row, 1, &warning, help, sizeof(help))
                    : SettingsOverlayRegions_EditWarning(locale,
                                                         OverlayRegionMenu_Label(locale, row), 1,
                                                         &warning, help, sizeof(help)));
            CHECK(!strchr(help, '{'));
            used = 0;
            length = strlen(help);
            for (unsigned line = 0; line < 19 && used < length; ++line) {
              ArInterfaceTextLine slice;
              CHECK(ArInterfaceText_WrapLine(help + used, length - used, 72,
                                             kArInterfaceTextMaximumBytes, &slice));
              used += slice.consumed;
            }
            CHECK(used == length);
          }
        }
  // The selected behavior is fully visible without opening Details, in every
  // locale and with either the Western or Japanese controls selected.
  for (unsigned r = 0; r < OverlayRegionMenu_Count(kOverlayRegionPage_Controls); ++r)
    for (unsigned locale = 0; locale < kArUiLocale_Count; ++locale)
      for (unsigned source = 0; source < kArRegionalSource_Count; ++source) {
        const OverlayRegionRow *row = OverlayRegionMenu_Row(kOverlayRegionPage_Controls, r);
        ActRaiserRegionalRulesView view = {0};
        view.choices[row->setting].source = source;
        char text[512];
        CHECK(OverlayRegionMenu_Preview(locale, &view, row, text, sizeof(text)));
        size_t used = 0, length = strlen(text);
        for (unsigned line = 0; line < 3 && used < length; ++line) {
          ArInterfaceTextLine slice;
          CHECK(ArInterfaceText_WrapLine(text + used, length - used, 70,
                                         kArInterfaceTextMaximumBytes, &slice));
          CHECK(slice.consumed);
          used += slice.consumed;
        }
        CHECK(used == length);
      }
  SettingsOverlay_SetRegionalHooks(NULL);
  SettingsOverlay_Close();
}

/* Optional visual-review artifact: real overlay input/rendering with an
 * isolated campaign model. No game launch, SRAM or player settings writes.
 * The concat manifest preserves dwell times without duplicating large BMPs. */
static void RegionalReviewFrame(SDL_Renderer *renderer, SDL_Surface *surface, FILE *timeline,
                                const char *directory, unsigned *index, double seconds) {
  char path[1024];
  const int n = snprintf(path, sizeof(path), "%s/%03u.bmp", directory, *index);
  CHECK(n > 0 && (size_t)n < sizeof(path));
  if (n <= 0 || (size_t)n >= sizeof(path)) return;
  SDL_SetRenderDrawColor(renderer, 12, 20, 32, 255);
  CHECK(SDL_RenderClear(renderer));
  SettingsOverlay_Render((ArRenderRectI){0, 0, surface->w, surface->h});
  CHECK(SDL_RenderPresent(renderer));
  CHECK(SDL_SaveBMP(surface, path));
  fprintf(timeline, "file '%03u.bmp'\nduration %.2f\n", (*index)++, seconds);
}

/* A chronological highlights capture: render after EVERY input, including
 * confirmation cancellation and intermediate tab/row navigation. Never splice
 * frames from another visit with a different horizontal tab-scroll position. */
static void CaptureRegionalHighlights(SDL_Renderer *renderer, SDL_Surface *surface, FILE *timeline,
                                      const char *directory, unsigned *frame) {
  NavToSection(kSection_Regional);
  NavToTab(kOverlayRegionPage_Presets);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  RowToKey("regional_profile_gameplay");
  RegionalReviewFrame(renderer, surface, timeline, directory, frame, 1.0);
  const struct {
    SDL_Keycode key;
    double seconds;
    const char *row;
  } steps[] = {
      {SDLK_RIGHT, 0.9, NULL},
      {SDLK_Z, 2.4, NULL},
      {SDLK_X, 0.9, "regional_profile_gameplay"},
      {SDLK_RIGHTBRACKET, 0.7, "regional_difficulty_level"},
      {SDLK_RIGHT, 0.6, NULL},
      {SDLK_RIGHT, 0.6, NULL},
      {SDLK_RIGHT, 0.9, NULL},
      {SDLK_DOWN, 0.7, "regional_terrain"},
      {SDLK_F3, 2.4, NULL},
      {SDLK_ESCAPE, 0.5, "regional_terrain"},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.8, "regional_bosses"},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.7, "regional_scrolls"},
      {SDLK_RIGHTBRACKET, 1.0, "regional_profile_population"},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.8, "regional_lair_reserves"},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.7, "regional_miracles"},
      {SDLK_RIGHTBRACKET, 1.0, "regional_magic_gesture"},
      {SDLK_RIGHT, 1.6, "regional_magic_gesture"},
      {SDLK_DOWN, 0.6, "regional_lives_display"},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.7, "regional_speed_range"},
      {SDLK_RIGHTBRACKET, 0.9, "regional_actor_art"},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.6, "regional_title_art"},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.12, NULL},
      {SDLK_DOWN, 0.8, "regional_music"},
      {SDLK_DOWN, 1.0, "regional_sequences"},
  };
  for (unsigned i = 0; i < sizeof(steps) / sizeof(steps[0]); ++i) {
    CHECK(SettingsOverlay_HandleKey(steps[i].key, true, false));
    if (steps[i].row) CHECK(!strcmp(SettingsOverlay_SelectedKey(), steps[i].row));
    if (i == 2) {
      int tab = -1;
      CHECK(SettingsOverlay_GetTabState(&tab, NULL) && tab == kOverlayRegionPage_Presets);
    }
    RegionalReviewFrame(renderer, surface, timeline, directory, frame, steps[i].seconds);
  }
}

static void CaptureRegionalReview(SDL_Renderer *renderer, SDL_Surface *surface) {
  const char *directory = getenv("AR_OVERLAY_REGIONAL_TOUR_DIR");
  if (!directory || !*directory || !renderer || !surface) return;
  char path[1024];
  const int n = snprintf(path, sizeof(path), "%s/tour.ffconcat", directory);
  CHECK(n > 0 && (size_t)n < sizeof(path));
  if (n <= 0 || (size_t)n >= sizeof(path)) return;
  FILE *timeline = fopen(path, "wb");
  CHECK(timeline);
  if (!timeline) return;
  fprintf(timeline, "ffconcat version 1.0\n");
  const Settings saved = g_settings;
  g_settings.show_debug_settings = false;
  const char *locale = getenv("AR_OVERLAY_REGIONAL_TOUR_LOCALE");
  g_settings.interface_language = locale ? atoi(locale) : 0;
  s_fake_region_active = true;
  s_fake_region = (ActRaiserRegionalRulesView){.campaign = {42},
                                               .revision = 1,
                                               .editable = true,
                                               .lair_history_ready = true,
                                               .lair_reload_ready = true};
  const SettingsOverlayRegionalHooks hooks = {.copy = FakeRegionalView,
                                              .request = FakeRegionalEdit,
                                              .difficulty = FakeDifficultyEdit,
                                              .preview = FakeRegionalPreview,
                                              .setting = FakeSettingEdit,
                                              .preview_setting = FakeSettingPreview};
  SettingsOverlay_SetRegionalHooks(&hooks);
  SettingsOverlay_Close();
  SettingsOverlay_Open();
  NavToSection(kSection_Video);
  unsigned frame = 0;
  if (getenv("AR_OVERLAY_REGIONAL_TOUR_SHORT")) {
    CaptureRegionalHighlights(renderer, surface, timeline, directory, &frame);
  } else {
    RegionalReviewFrame(renderer, surface, timeline, directory, &frame, 0.6);
    for (unsigned section = kSection_Video; section < kSection_Regional; ++section) {
      CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
      RegionalReviewFrame(renderer, surface, timeline, directory, &frame, 0.22);
    }
    NavToTab(kOverlayRegionPage_Presets);
    RegionalReviewFrame(renderer, surface, timeline, directory, &frame, 1.8);
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    for (unsigned page = 0; page < kOverlayRegionPage_Count; ++page) {
      NavToTab(page);
      for (unsigned row = 0; row < OverlayRegionMenu_Count(page); ++row) {
        RowToKey(OverlayRegionMenu_Row(page, row)->key);
        RegionalReviewFrame(renderer, surface, timeline, directory, &frame, 3.0);
      }
    }
    // Review both warnings without accepting edits or queuing redevelopment.
    NavToTab(kOverlayRegionPage_Towns);
    RowToKey("regional_development");
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
    RegionalReviewFrame(renderer, surface, timeline, directory, &frame, 4.0);
    CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
    RowToKey("regional_profile_population");
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
    RegionalReviewFrame(renderer, surface, timeline, directory, &frame, 5.0);
    CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
    s_fake_region.lair_history_estimated = s_fake_region.lair_reload_estimated = true;
    RowToKey("regional_lair_reserves");
    RegionalReviewFrame(renderer, surface, timeline, directory, &frame, 3.0);
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
    RegionalReviewFrame(renderer, surface, timeline, directory, &frame, 4.0);
    CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
    // Requested JP art without a donor stays JP; help explains the US fallback.
    NavToTab(kOverlayRegionPage_Presentation);
    RowToKey("regional_actor_art");
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
    SettingsOverlay_Close();
    SettingsOverlay_Open();
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    RegionalReviewFrame(renderer, surface, timeline, directory, &frame, 3.0);
    CHECK(SettingsOverlay_HandleKey(SDLK_F3, true, false));
    RegionalReviewFrame(renderer, surface, timeline, directory, &frame, 5.0);
    CHECK(SettingsOverlay_HandleKey(SDLK_ESCAPE, true, false));
    NavToTab(kOverlayRegionPage_Action);
    RowToKey("regional_difficulty_level");
    for (unsigned choice = 0; choice < kArRegionalDifficultyChoice_Count; ++choice) {
      if (choice) CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
      RegionalReviewFrame(renderer, surface, timeline, directory, &frame, 3.0);
    }
    NavToTab(kOverlayRegionPage_Presets);
    RowToKey("regional_profile_gameplay");
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
    RegionalReviewFrame(renderer, surface, timeline, directory, &frame, 2.0);
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    RegionalReviewFrame(renderer, surface, timeline, directory, &frame, 5.0);
    CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  }
  fprintf(timeline, "file '%03u.bmp'\n", frame - 1);
  CHECK(!fclose(timeline));
  SettingsOverlay_Close();
  SettingsOverlay_SetRegionalHooks(NULL);
  g_settings = saved;
}

static bool s_dump_catalog;
static void CheckCatalogEntry(const char *key, const char *english) {
  if (s_dump_catalog) {
    printf("%s\t%s\n", key, english);
    return;
  }
  for (int locale = 0; locale < kArUiLocale_Count; ++locale) {
    const char *text = ArUiCatalog_Text((ArUiLocale)locale, key, NULL);
    if (!text[0] || (!locale && strcmp(text, english))) {
      fprintf(stderr, "catalog missing/drifted: %s (%s)\n", key,
              ArUiCatalog_LocaleTag((ArUiLocale)locale));
      CHECK(false);
    }
  }
}

static void CheckLayerHelpCatalog(void) {
  char key[128];
  for (int kind = kActionBgTunerRow_Header; kind <= kActionBgTunerRow_Reset; ++kind) {
    ActionBgTunerRow row = {.kind = (ActionBgTunerRowKind)kind};
    snprintf(key, sizeof(key), "overlay.layer.action.help.%d", kind);
    CheckCatalogEntry(key, ActionBgTuner_RowHelp(&row));
  }
  CheckCatalogEntry("overlay.layer.diorama.help.header",
                    DioramaLayerEditor_RowHelp(kDioramaEditorRow_Header, kDioramaEditorParam_None,
                                               kDioramaDepth_Flat));
  CheckCatalogEntry("overlay.layer.diorama.help.reset",
                    DioramaLayerEditor_RowHelp(kDioramaEditorRow_ResetRoom,
                                               kDioramaEditorParam_None, kDioramaDepth_Flat));
  for (int shape = 0; shape < kDioramaDepth_StrategyCount; ++shape) {
    snprintf(key, sizeof(key), "overlay.layer.diorama.help.shape.%d", shape);
    CheckCatalogEntry(key,
                      DioramaLayerEditor_RowHelp(kDioramaEditorRow_Plane, kDioramaEditorParam_None,
                                                 (DioramaDepthStrategy)shape));
  }
  for (int param = kDioramaEditorParam_Depth; param <= kDioramaEditorParam_Order; ++param) {
    snprintf(key, sizeof(key), "overlay.layer.diorama.help.param.%d", param);
    CheckCatalogEntry(key,
                      DioramaLayerEditor_RowHelp(kDioramaEditorRow_Param, (DioramaEditorParam)param,
                                                 kDioramaDepth_Flat));
  }
}

static void CheckLayerCaptionParity(const char *label, const char *value,
                                    const SettingsOverlayLayerText *text, ArUiLocale locale) {
  CHECK(text->label[0] && text->help && text->help[0]);
  if (locale == kArUiLocale_English) {
    /* The authentic atlas uppercases ASCII. Capitalization of keyed captions
     * may differ; words, quantities, scope and expansion indicators may not. */
    CHECK(!SDL_strcasecmp(label, text->label));
    CHECK(!SDL_strcasecmp(value, text->value));
  }
}

static void CheckLayerRowPresentation(void) {
  const struct {
    const char *family;
    int count;
  } enums[] = {
      {"action.edge", kActionBgEdge_RawWrap + 1},
      {"action.motion", kActionBgMotion_NormalScroll + 1},
      {"action.anchor", kActionBgBandAnchor_World + 1},
      {"action.extent", kActionBgExtent_Fixed + 1},
      {"action.source", kActionBgSource_AuthenticViewport + 1},
      {"action.role", kActionBgLayerRole_Backdrop + 1},
      {"diorama.shape", kDioramaDepth_StrategyCount},
      {"diorama.direction", kDioramaStack_DirectionCount},
  };
  for (size_t f = 0; f < sizeof(enums) / sizeof(enums[0]); ++f) {
    for (int v = 0; v < enums[f].count; ++v) {
      char key[128];
      snprintf(key, sizeof(key), "overlay.layer.%s.%d", enums[f].family, v);
      for (int locale = 0; locale < kArUiLocale_Count; ++locale)
        CHECK(ArUiCatalog_Text((ArUiLocale)locale, key, NULL)[0]);
    }
  }
  DioramaLayerOrderTable table = {0};
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 1, 2);
  CHECK(room);
  if (!room) return;
  DioramaEditorContext context = {.room_live = true, .map_group = 1, .map_number = 2};
  unsigned params = 0;
  for (int shape = 0; shape < kDioramaDepth_StrategyCount; ++shape) {
    for (int p = 0; p < DioramaLayerOrder_PlaneCount(); ++p) {
      int plane = DioramaLayerOrder_PlaneAt(p);
      context.selected_plane = plane;
      DioramaLayerEditor_SetStrategy(&room->planes[plane], (DioramaDepthStrategy)shape);
      if (shape == kDioramaDepth_Stack) {
        room->planes[plane].set_stack_density = true;
        room->planes[plane].stack_density = 14.0f;
      }
      DioramaEditorRow rows[kDioramaEditorRowMax];
      int count = DioramaLayerEditor_BuildRows(&table, &context, 0, rows, kDioramaEditorRowMax);
      for (int i = 0; i < count; ++i) {
        DioramaEditorRow before = rows[i];
        CHECK(rows[i].room_live && rows[i].map_group == 1 && rows[i].map_number == 2);
        if (rows[i].param) params |= 1u << rows[i].param;
        if (rows[i].kind == kDioramaEditorRow_Param ||
            rows[i].kind == kDioramaEditorRow_ParamEnum) {
          char key[128];
          if (rows[i].param == kDioramaEditorParam_Copies &&
              rows[i].strategy == kDioramaDepth_Voxel)
            snprintf(key, sizeof(key), "overlay.layer.diorama.slices");
          else
            snprintf(key, sizeof(key), "overlay.layer.diorama.param.%d", rows[i].param);
          CheckCatalogEntry(key, rows[i].label);
        }
        for (int locale = 0; locale < kArUiLocale_Count; ++locale) {
          SettingsOverlayLayerText text;
          SettingsOverlay_LocalizedDioramaRow((ArUiLocale)locale, &rows[i], &text);
          CheckLayerCaptionParity(rows[i].label, rows[i].value, &text, (ArUiLocale)locale);
          CHECK(!memcmp(&before, &rows[i], sizeof(before)));
        }
      }
    }
  }
  CHECK(params == ((1u << (kDioramaEditorParam_Order + 1)) - 2));
  context.room_live = false;
  DioramaEditorRow offline[kDioramaEditorRowMax];
  CHECK(DioramaLayerEditor_BuildRows(NULL, &context, 0, offline, kDioramaEditorRowMax) == 1);
  CHECK(!offline[0].room_live);
  SettingsOverlayLayerText text;
  SettingsOverlay_LocalizedDioramaRow(kArUiLocale_French, &offline[0], &text);
  CHECK(!strcmp(text.label,
                ArUiCatalog_Text(kArUiLocale_French, "overlay.layer.diorama.enter", NULL)));

  ActionBgTuner_ResetSession();
  ActionBgPlan plan;
  ActionBgPlan_InitNative(&plan);
  plan.layer[0].role = kActionBgLayerRole_Playfield;
  plan.layer[0].source = kActionBgSource_WorldMap;
  plan.layer[0].world_width = 4096;
  plan.layer[0].world_height = 512;
  plan.layer[0].horizontal_extent = (ActionBgHorizontalExtent){kActionBgExtent_Fixed, 32, 48};
  plan.layer[0].vertical_extent = (ActionBgVerticalExtent){kActionBgExtent_Fixed, 16, 24};
  plan.layer[0].band_count = 1;
  plan.layer[0].bands[0] = (ActionBgBand){.y0 = 136,
                                          .y1 = 224,
                                          .edge = kActionBgEdge_Repeat,
                                          .horizontal_extent = {kActionBgExtent_Fixed, 16, 24}};
  CHECK(ActionBgTuner_ObservePlan(1, 2, &plan, (ActionBgTunerLimits){120, 120, 64, 64}));
  ActionBgTunerRow layer = {
      .kind = kActionBgTunerRow_Layer, .layer = 0, .band = -1, .selectable = true};
  ActionBgTunerRow band = {
      .kind = kActionBgTunerRow_BandHeader, .layer = 0, .band = 0, .selectable = true};
  CHECK(ActionBgTuner_Activate(&layer) == kActionBgTunerResult_Changed);
  CHECK(ActionBgTuner_Activate(&band) == kActionBgTunerResult_Changed);
  ActionBgTunerRow rows[kActionBgTunerRowMax];
  int count = ActionBgTuner_BuildRows(rows, kActionBgTunerRowMax);
  unsigned kinds = 0;
  for (int i = 0; i < count; ++i)
    kinds |= 1u << rows[i].kind;
  CHECK(kinds == ((1u << (kActionBgTunerRow_Reset + 1)) - 1));
  /* Changing the owner after building a snapshot must not change its captions.
   * This catches accidental presentation-time access to the live draft. */
  ActionBgTuner_ResetSession();
  for (int i = 0; i < count; ++i) {
    ActionBgTunerRow before = rows[i];
    if (rows[i].kind != kActionBgTunerRow_Header && rows[i].kind != kActionBgTunerRow_Layer &&
        rows[i].kind != kActionBgTunerRow_BandHeader) {
      char key[128];
      snprintf(key, sizeof(key), "overlay.layer.action.label.%d", rows[i].kind);
      CheckCatalogEntry(key, rows[i].label);
    }
    for (int locale = 0; locale < kArUiLocale_Count; ++locale) {
      SettingsOverlay_LocalizedActionBgRow((ArUiLocale)locale, &rows[i], &text);
      CheckLayerCaptionParity(rows[i].label, rows[i].value, &text, (ArUiLocale)locale);
      CHECK(!memcmp(&before, &rows[i], sizeof(before)));
    }
  }
  DioramaLayerOrder_ClearTable(&table);
}

static void CheckCompleteDescriptorCatalog(void) {
  /* Compile the real registry, including macros and debug-only settings. A
   * second source parser would miss conditional/expanded descriptors. */
  for (int i = 0; i < g_setting_desc_count; ++i) {
    const SettingDesc *desc = &g_setting_descs[i];
    char key[192];
    snprintf(key, sizeof(key), "setting.%s.label", desc->key);
    CheckCatalogEntry(key, desc->label);
    if (desc->tooltip && desc->tooltip[0]) {
      snprintf(key, sizeof(key), "setting.%s.help", desc->key);
      CheckCatalogEntry(key, desc->tooltip);
    }
    for (int v = 0; desc->enum_labels && v < desc->enum_count; ++v) {
      snprintf(key, sizeof(key), "setting.%s.value.%d", desc->key, v);
      /* The WIP notice is display text, not a new persisted mode name. */
      const char *caption = desc->field == &g_settings.diorama_mode && v == kAction3D_Voxel
          ? "Voxel 3D (WIP)" : desc->enum_labels[v];
      CheckCatalogEntry(key, caption);
    }
  }
  /* Controller names come from the input owner; adding a named button/axis
   * requires a caption without affecting the numeric persisted identity. */
  for (int kind = kInputBind_PadButton; kind <= kInputBind_PadAxis; ++kind) {
    int count = kind == kInputBind_PadButton ? SDL_GAMEPAD_BUTTON_COUNT : SDL_GAMEPAD_AXIS_COUNT;
    for (int code = 0; code < count; ++code) {
      for (int negative = 0; negative <= (kind == kInputBind_PadAxis); ++negative) {
        uint32 binding = INPUT_BIND_MAKE(kind, code, negative);
        const char *name = InputMap_BindingName(binding);
        if (!name || !name[0]) continue;
        char key[80];
        snprintf(key, sizeof(key), "overlay.binding.%s.%d.%d",
                 kind == kInputBind_PadButton ? "button" : "axis", code, negative);
        CheckCatalogEntry(key, name);
      }
    }
  }
}

static void CheckDynamicInterfaceValues(void) {
  Settings before = g_settings;
  int hz = HostDisplayStatus_NominalRefreshHz();
  bool vsync = HostDisplayStatus_VsyncActive();
  char value[512], serialized[512];
  struct {
    const char *setting;
    const char *text;
    const char *key;
  } cases[] = {
      {"hud_scale_percent", "match", "overlay.value.match_game"},
      {"menu_scale_percent", "auto", "overlay.value.auto"},
      {"save_master_hp", "leave-as-is", "overlay.value.leave"},
      {"save_angel_hp_current", "leave-as-is", "overlay.value.leave"},
      {"save_score_fillmore_1", "leave-as-is", "overlay.value.leave"},
      {"save_player_name", "", "overlay.value.leave"},
      {"bind_key_up", "Unbound", "overlay.binding.unbound"},
  };
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
    const SettingDesc *desc = Settings_Find(cases[i].setting);
    CHECK(desc && Settings_SetText(desc, cases[i].text) != kSettingChange_Rejected);
    for (int locale = 0; locale < kArUiLocale_Count; ++locale) {
      SettingsOverlay_LocalizedValue((ArUiLocale)locale, desc, value, sizeof(value));
      CHECK(!strcmp(value, ArUiCatalog_Text((ArUiLocale)locale, cases[i].key, NULL)));
    }
  }
  /* User/device/keycap text is literal. No runtime matching of English labels,
   * no catalog strings written to settings.ini or save fields. */
  snprintf(g_settings.save_player_name, sizeof(g_settings.save_player_name), "Auto");
  g_settings.save_master_hp = 15;
  g_settings.save_angel_hp_current = 1;
  CHECK(Settings_SetText(Settings_Find("save_score_fillmore_1"), "210") != kSettingChange_Rejected);
  const char *literal[] = {"save_player_name", "save_master_hp", "save_angel_hp_current",
                           "save_score_fillmore_1"};
  for (size_t i = 0; i < sizeof(literal) / sizeof(literal[0]); ++i) {
    const SettingDesc *desc = Settings_Find(literal[i]);
    Settings_FormatValue(desc, serialized, sizeof(serialized));
    SettingsOverlay_LocalizedValue(kArUiLocale_Japanese, desc, value, sizeof(value));
    CHECK(!strcmp(serialized, value));
  }
  const SettingDesc *refresh = Settings_Find("refresh_mode");
  g_settings.refresh_mode = kRefreshMode_Vsync;
  HostDisplayStatus_SetVsyncActive(false);
  SettingsOverlay_LocalizedValue(kArUiLocale_French, refresh, value, sizeof(value));
  CHECK(!strcmp(value,
                ArUiCatalog_Text(kArUiLocale_French, "overlay.value.vsync_unavailable", NULL)));
  HostDisplayStatus_SetNominalRefreshHz(144);
  HostDisplayStatus_SetVsyncActive(true);
  SettingsOverlay_LocalizedValue(kArUiLocale_Japanese, refresh, value, sizeof(value));
  CHECK(!strcmp(value, "Vsync 144Hz"));
  Settings_FormatValue(refresh, serialized, sizeof(serialized));
  CHECK(!strcmp(serialized, "Vsync"));
  const SettingDesc *binding = Settings_Find("bind_key_up");
  CHECK(Settings_SetText(binding, "Key 4 A") != kSettingChange_Rejected);
  SettingsOverlay_LocalizedValue(kArUiLocale_French, binding, value, sizeof(value));
  CHECK(!strcmp(value, "Touche A"));
  Settings_FormatValue(binding, serialized, sizeof(serialized));
  CHECK(!strcmp(serialized, "Key 4 A"));
  CHECK(Settings_SetText(binding, "Pad R-Stick Up") != kSettingChange_Rejected);
  SettingsOverlay_LocalizedValue(kArUiLocale_German, binding, value, sizeof(value));
  CHECK(!strcmp(value, "Pad R-Stick hoch"));
  Settings_FormatValue(binding, serialized, sizeof(serialized));
  CHECK(!strcmp(serialized, "Pad R-Stick Up"));
  /* The harness has no connected controllers: test both hotplug-following and
   * explicit disconnected slot captions without depending on local hardware. */
  g_settings.input_gamepad_slot = 0;
  SettingsOverlay_LocalizedValue(kArUiLocale_Japanese, Settings_Find("input_gamepad_slot"), value,
                                 sizeof(value));
  CHECK(!strcmp(value, "最初の接続"));
  g_settings.input_gamepad_slot = 7;
  SettingsOverlay_LocalizedValue(kArUiLocale_French, Settings_Find("input_gamepad_slot"), value,
                                 sizeof(value));
  CHECK(!strcmp(value, "Manette 7 (déconnectée)"));
  const SettingsLocalizationPack packs[] = {
      {.id = "literal", .name = "common.save {slot}", .locale = "en-CA", .manifest = "pack.ini"},
  };
  CHECK(Settings_SetLocalizationPacks(packs, 1));
  g_settings.localization_content = 2;
  SettingsOverlay_LocalizedValue(kArUiLocale_Japanese, Settings_Find("localization_content"), value,
                                 sizeof(value));
  CHECK(!strcmp(value, "common.save {slot} (en-CA) [literal]"));
  CHECK(Settings_SetLocalizationPacks(NULL, 0));
  /* Small buffers must never split a translated UTF-8 caption. */
  g_settings.menu_scale_percent = 0;
  char tiny[4] = {0};
  CHECK(SettingsOverlay_LocalizedValue(kArUiLocale_Japanese, Settings_Find("menu_scale_percent"),
                                       tiny, sizeof(tiny)) == 6);
  CHECK(!strcmp(tiny, "自"));
  HostDisplayStatus_SetNominalRefreshHz(hz);
  HostDisplayStatus_SetVsyncActive(vsync);
  g_settings = before;
}

static void CheckDecisions(SDL_Renderer *renderer, SDL_Surface *surface) {
  SettingsOverlay_Close();
  CHECK(SettingsOverlay_TakeDecisionResult() == kOverlayDecision_None);
  const int language = g_settings.interface_language;
  for (int locale = 0; locale < kArUiLocale_Count; ++locale) {
    g_settings.interface_language = locale;
    CHECK(SettingsOverlay_BeginDecision("overlay.region.continue_title",
                                        "overlay.region.legacy_estimate",
                                        "overlay.region.acknowledge"));
    CHECK(SettingsOverlay_IsOpen());
    CHECK(!SettingsOverlay_BeginDecision("a", "b", "c"));
    CHECK(SettingsOverlay_TakeDecisionResult() == kOverlayDecision_Pending);
    CHECK(SettingsOverlay_HandleKey(SDLK_RETURN, true, true)); /* Held key never consents. */
    CHECK(SettingsOverlay_IsOpen());
    SettingsOverlay_Render((ArRenderRectI){0, 0, surface->w, surface->h});
    SDL_RenderPresent(renderer);
    const char *directory = getenv("AR_OVERLAY_DECISION_PREVIEW_DIR");
    if (directory && *directory) {
      char path[1024];
      snprintf(path, sizeof(path), "%s/continue-%s.bmp", directory,
               ArUiCatalog_LocaleTag((ArUiLocale)locale));
      CHECK(SDL_SaveBMP(surface, path));
    }
    CHECK(SettingsOverlay_HandleKey(SDLK_RETURN, true, false)); /* Default is Cancel. */
    CHECK(!SettingsOverlay_IsOpen());
    CHECK(SettingsOverlay_TakeDecisionResult() == kOverlayDecision_Cancelled);
    char body[2048];
    const uint16_t removed[6] = {128, 128, 128, 128, 128, 128};
    CHECK(SettingsOverlayRegions_PopulationConfirmation((ArUiLocale)locale, kArRegionalSource_Japan,
                                                        removed, body, sizeof(body)));
    CHECK(SettingsOverlay_BeginDecisionText("overlay.region.population_label", body,
                                            "overlay.region.population_accept"));
    memset(body, 'X', strlen(body)); /* Overlay owns its copy, not the caller's buffer. */
    SettingsOverlay_Render((ArRenderRectI){0, 0, surface->w, surface->h});
    SDL_RenderPresent(renderer);
    if (directory && *directory) {
      char path[1024];
      snprintf(path, sizeof(path), "%s/population-%s.bmp", directory,
               ArUiCatalog_LocaleTag((ArUiLocale)locale));
      CHECK(SDL_SaveBMP(surface, path));
    }
    CHECK(SettingsOverlay_HandleKey(SDLK_RETURN, true, false));
    CHECK(SettingsOverlay_TakeDecisionResult() == kOverlayDecision_Cancelled);
    CHECK(SettingsOverlay_TakeDecisionResult() == kOverlayDecision_None);
    CHECK(SettingsOverlay_BeginDecision("overlay.region.continue_title",
                                        "overlay.region.legacy_estimate",
                                        "overlay.region.acknowledge"));
    CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
    CHECK(SettingsOverlay_HandleKey(SDLK_RETURN, true, false));
    CHECK(SettingsOverlay_TakeDecisionResult() == kOverlayDecision_Accepted);
    CHECK(!SettingsOverlay_IsOpen());
    CHECK(SettingsOverlay_BeginDecision("overlay.region.continue_title",
                                        "overlay.region.adoption_failed",
                                        "overlay.decision.retry"));
    CHECK(SettingsOverlay_HandleKey(SDLK_ESCAPE, true, false));
    CHECK(SettingsOverlay_TakeDecisionResult() == kOverlayDecision_Cancelled);
    CHECK(SettingsOverlay_BeginNotice("overlay.region.population_label",
                                      "overlay.region.population_complete",
                                      "overlay.region.acknowledge"));
    CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
    CHECK(SettingsOverlay_HandleKey(SDLK_RETURN, true, true));
    CHECK(SettingsOverlay_TakeDecisionResult() == kOverlayDecision_Pending);
    SettingsOverlay_Render((ArRenderRectI){0, 0, surface->w, surface->h});
    SDL_RenderPresent(renderer);
    CHECK(SettingsOverlay_HandleKey(SDLK_RETURN, true, false));
    CHECK(SettingsOverlay_TakeDecisionResult() == kOverlayDecision_Accepted);
  }
  CHECK(!SettingsOverlay_BeginDecision(NULL, "b", "c"));
  g_settings.interface_language = language;
  SettingsOverlay_Open();
}

static void CheckInterfaceCatalogs(SDL_Renderer *renderer, SDL_Surface *surface) {
  CheckCompleteDescriptorCatalog();
  CheckLayerHelpCatalog();
  CheckLayerRowPresentation();
  CheckDynamicInterfaceValues();
  Settings before = g_settings;
  const SettingDesc *language = Settings_Find("interface_language");
  const SettingDesc *font = Settings_Find("localization_font_sampling");
  CHECK(language && language->category == kSettingCat_Interface);
  NavToSection(kSection_Localization);
  NavToTab(0);
  CHECK(OverlayTouch_TabCount() == 2);
  OverlayTouchRow language_row;
  CHECK(OverlayTouch_RowAt(0, &language_row) && language_row.desc == language);
  CHECK(OverlayTouch_RowAt(1, &language_row) &&
        language_row.desc == Settings_Find("localization_content"));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  RowToKey("interface_language");
  int native_sampling = g_settings.localization_font_sampling;
  char value[256], serialized[256];
  for (int locale = 0; locale < kArUiLocale_Count; ++locale) {
    CHECK(Settings_SetText(language, ArUiCatalog_LocaleTag((ArUiLocale)locale)) !=
          kSettingChange_Rejected);
    CHECK(g_settings.localization_content == before.localization_content);
    CHECK(g_settings.localization_presentation == before.localization_presentation);
    CHECK(g_settings.localization_font_sampling == native_sampling);
#ifdef AR_OVERLAY_UI_FONT
    CHECK(SettingsOverlay_InterfaceLocale() == (ArUiLocale)locale);
#else
    CHECK(SettingsOverlay_InterfaceLocale() == kArUiLocale_English);
#endif
    Settings_FormatValue(language, serialized, sizeof(serialized));
    CHECK(!strcmp(serialized, ArUiCatalog_LocaleTag((ArUiLocale)locale)));
    SettingsOverlay_LocalizedValue((ArUiLocale)locale, font, value, sizeof(value));
    Settings_FormatValue(font, serialized, sizeof(serialized));
    CHECK(!strcmp(serialized, native_sampling == 0 ? "Crisp" : "Smooth"));
    CHECK(!strcmp(SettingsOverlay_LocalizedLabel((ArUiLocale)locale, language),
                  ArUiCatalog_Text((ArUiLocale)locale, "setting.interface_language.label", NULL)));
    CHECK(!strcmp(SettingsOverlay_LocalizedGameChangeHeading((ArUiLocale)locale,
                                                             kSettingGameChange_OriginalBugFix),
                  ArUiCatalog_Text((ArUiLocale)locale, "overlay.group.original_bug_fixes", NULL)));
    CHECK(!strcmp(SettingsOverlay_LocalizedGameChangeHeading((ArUiLocale)locale,
                                                             kSettingGameChange_QualityOfLife),
                  ArUiCatalog_Text((ArUiLocale)locale, "overlay.group.quality_of_life", NULL)));
    /* Traversal, help, and reset prompts use the actual shaped overlay. The
     * same loop also runs in no-TTF builds, which must remain English/readable. */
    int tab_count = 0;
    CHECK(SettingsOverlay_GetTabState(NULL, &tab_count));
    for (int tab = 0; tab < tab_count; ++tab) {
      NavToTab(tab);
      if (renderer && surface) {
        SDL_SetRenderDrawColor(renderer, 32, 24, 16, 255);
        CHECK(SDL_RenderClear(renderer));
        SettingsOverlay_Render((ArRenderRectI){0, 0, surface->w, surface->h});
        CHECK(SDL_RenderPresent(renderer));
        const char *prefix = getenv("AR_OVERLAY_CATALOG_TEST_PREFIX");
        if (prefix && prefix[0]) {
          char path[1024];
          int size = snprintf(path, sizeof(path), "%s-%s-%d.bmp", prefix,
                              ArUiCatalog_LocaleTag((ArUiLocale)locale), tab);
          CHECK(size > 0 && size < (int)sizeof(path));
          if (size > 0 && size < (int)sizeof(path)) CHECK(SDL_SaveBMP(surface, path));
        }
      }
    }
  }
  /* Keyed presentation must not translate user-authored values or custom
   * formatting; even a pack named exactly like a catalog key is just data. */
  SettingDesc copy = *font;
  copy.key = "unknown_user_setting";
  copy.label = "common.save";
  CHECK(!strcmp(SettingsOverlay_LocalizedLabel(kArUiLocale_Japanese, &copy), "common.save"));
  SettingsOverlay_LocalizedValue(kArUiLocale_Japanese, &copy, value, sizeof(value));
  Settings_FormatValue(&copy, serialized, sizeof(serialized));
  CHECK(!strcmp(value, serialized));
  NavToTab(0);
  RowToKey("interface_language");
  /* Use the real menu change/persistence path too, not just direct formatting.
   * Feedback must occupy the description region without covering the title. */
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  if (renderer && surface) {
    CHECK(SDL_RenderClear(renderer));
    SettingsOverlay_Render((ArRenderRectI){0, 0, surface->w, surface->h});
    CHECK(SDL_RenderPresent(renderer));
    const char *prefix = getenv("AR_OVERLAY_CATALOG_TEST_PREFIX");
    if (prefix && prefix[0]) {
      char path[1024];
      int size = snprintf(path, sizeof(path), "%s-feedback.bmp", prefix);
      CHECK(size > 0 && size < (int)sizeof(path));
      if (size > 0 && size < (int)sizeof(path)) CHECK(SDL_SaveBMP(surface, path));
    }
  }
  g_settings = before;
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  NavToTab(0);
  NavToSection(kSection_Video);
}

static uint8_t *ReadOptionalRom(size_t *size_out) {
  const char *path = getenv("AR_OVERLAY_TEST_ROM");
  *size_out = 0;
  if (!path || !path[0]) return NULL;
  FILE *file = fopen(path, "rb");
  if (!file) return NULL;
  if (fseek(file, 0, SEEK_END) != 0) {
    fclose(file);
    return NULL;
  }
  long size = ftell(file);
  if (size <= 0 || fseek(file, 0, SEEK_SET) != 0) {
    fclose(file);
    return NULL;
  }
  uint8_t *data = (uint8_t *)malloc((size_t)size);
  if (!data || fread(data, 1, (size_t)size, file) != (size_t)size) {
    free(data);
    fclose(file);
    return NULL;
  }
  fclose(file);
  *size_out = (size_t)size;
  return data;
}

/* The gamepad menu gate remains connection-based. Keyboard arbitration is
 * activity-based in Auto: an idle connected pad does not lock out a keyboard,
 * but a native pad event wins over a simultaneous Steam-generated key. */
static bool MenuGamepadOwns(int input_device, int gamepad_count) {
  return input_device != kInputDevice_Keyboard && gamepad_count > 0;
}
static void CheckMenuInputHints(void) {
  const Settings saved = g_settings;
  char text[128];
  MenuNav nav;
  CHECK(OverlayMenuInput_KeyNav(SDLK_RETURN, &nav) && nav == kMenuNav_Confirm);
  CHECK(OverlayMenuInput_KeyNav(SDLK_ESCAPE, &nav) && nav == kMenuNav_Close);
  CHECK(!OverlayMenuInput_KeyNav(SDLK_F2, &nav));
  CHECK(OverlayMenuInput_Hint(text, sizeof(text), kMenuNav_Confirm, kInputClass_Keyboard));
  CHECK(!strcmp(text, "Z"));
  CHECK(OverlayMenuInput_Hint(text, sizeof(text), kMenuNav_Back, kInputClass_Keyboard));
  CHECK(!strcmp(text, "X"));
  /* Every displayed keyboard hint must actually invoke its command. Reserved
   * keys win, duplicate imported bindings use dispatch order, and an unbound
   * control is omitted unless a universal shortcut can perform it. */
  const SDL_Scancode keys[] = {SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_F1,     SDL_SCANCODE_F2,
                               SDL_SCANCODE_F3,      SDL_SCANCODE_ESCAPE, SDL_SCANCODE_RETURN,
                               SDL_SCANCODE_UP,      SDL_SCANCODE_TAB,    SDL_SCANCODE_LEFTBRACKET,
                               SDL_SCANCODE_G};
  for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
    for (int action = kInputAction_B; action <= kInputAction_R; ++action)
      g_settings.input_bind[kInputClass_Keyboard][action] =
          keys[i] ? INPUT_BIND_MAKE(kInputBind_Key, keys[i], false) : 0;
    for (int command = kMenuNav_Up; command <= kMenuNav_Details; ++command) {
      if (!OverlayMenuInput_Hint(text, sizeof(text), command, kInputClass_Keyboard)) continue;
      SDL_Scancode code = SDL_GetScancodeFromName(text);
      CHECK(code != SDL_SCANCODE_UNKNOWN);
      CHECK(OverlayMenuInput_KeyNav(SDL_GetKeyFromScancode(code, 0, false), &nav));
      CHECK(nav == command);
    }
  }
  g_settings = saved;
  g_settings.input_bind[kInputClass_Keyboard][kInputAction_L] =
      INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_F2, false);
  g_settings.show_debug_settings = false;
  CHECK(OverlayMenuInput_KeyNav(SDLK_F2, &nav) && nav == kMenuNav_TabPrev);
  CHECK(OverlayMenuInput_Hint(text, sizeof(text), kMenuNav_TabPrev, kInputClass_Keyboard));
  CHECK(!strcmp(text, "F2"));
  g_settings.show_debug_settings = true;
  CHECK(!OverlayMenuInput_KeyNav(SDLK_F2, &nav));
  CHECK(OverlayMenuInput_Hint(text, sizeof(text), kMenuNav_TabPrev, kInputClass_Keyboard));
  CHECK(!strcmp(text, "["));
  CHECK(OverlayMenuInput_PairHint(text, sizeof(text), kMenuNav_TabPrev, kMenuNav_TabNext,
                                  kInputClass_Gamepad));
  CHECK(!strcmp(text, "LB/RB"));
  CHECK(OverlayMenuInput_PairHint(text, sizeof(text), kMenuNav_Up, kMenuNav_Down,
                                  kInputClass_Gamepad));
  CHECK(!strcmp(text, "D-Pad Up/Down"));
  g_settings.input_bind[kInputClass_Gamepad][kInputAction_Up] = 0;
  g_settings.input_stick_as_dpad = true;
  CHECK(OverlayMenuInput_Hint(text, sizeof(text), kMenuNav_Up, kInputClass_Gamepad));
  CHECK(!strcmp(text, "LS Up"));
  g_settings.input_stick_as_dpad = false;
  CHECK(!OverlayMenuInput_Hint(text, sizeof(text), kMenuNav_Up, kInputClass_Gamepad));
  g_settings = saved;
}

static void CheckMenuHintDevice(SDL_Renderer *renderer, SDL_Surface *surface) {
  const Settings saved = g_settings;
  for (int device = kInputClass_Keyboard; device <= kInputClass_Gamepad; ++device)
    for (int action = 0; action < kInputAction_Count; ++action)
      g_settings.input_bind[device][action] = InputMap_DefaultBinding(action, device);
  g_settings.input_bind[kInputClass_Gamepad][kInputAction_Up] =
      INPUT_BIND_MAKE(kInputBind_PadButton, SDL_GAMEPAD_BUTTON_NORTH, false);
  g_settings.input_bind[kInputClass_Gamepad][kInputAction_X] =
      INPUT_BIND_MAKE(kInputBind_PadButton, SDL_GAMEPAD_BUTTON_DPAD_UP, false);
  CHECK(SDL_InitSubSystem(SDL_INIT_GAMEPAD));
  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  desc.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1;
  desc.name = "Overlay hint test";
  const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
  CHECK(id != 0);
  if (!id) {
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    return;
  }
  SDL_Event event = {0};
  event.type = SDL_EVENT_GAMEPAD_ADDED;
  event.gdevice.which = id;
  InputMap_HandleEvent(&event);
  CHECK(InputMap_GamepadCount() == 1);
  s_fake_region_active = true;
  s_fake_region = (ActRaiserRegionalRulesView){.revision = 1,
                                               .editable = true,
                                               .lair_history_ready = true,
                                               .lair_reload_ready = true,
                                               .campaign = {42}};
  s_fake_region.effective.retry_score = kArRegionalSource_Japan;
  s_fake_region.requested = s_fake_region.effective;
  const SettingsOverlayRegionalHooks hooks = {.copy = FakeRegionalView,
                                              .request = FakeRegionalEdit,
                                              .difficulty = FakeDifficultyEdit,
                                              .preview = FakeRegionalPreview,
                                              .setting = FakeSettingEdit,
                                              .preview_setting = FakeSettingPreview};
  SettingsOverlay_SetRegionalHooks(&hooks);
  g_settings.input_device = kInputDevice_Gamepad;
  SettingsOverlay_Open();
  CHECK(SettingsOverlay_MenuInputDevice() == kInputClass_Gamepad);
  g_settings.input_device = kInputDevice_Auto;
  NavToSection(kSection_Regional);
  NavToTab(kOverlayRegionPage_Presets);
  SettingsOverlay_HandleKey(SDLK_RETURN, true, false);
  RowToKey("regional_profile_presentation");
  CHECK(SettingsOverlay_MenuInputDevice() == kInputClass_Keyboard);
  event.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
  event.gbutton.which = id + 1;
  event.gbutton.button = SDL_GAMEPAD_BUTTON_NORTH;
  SettingsOverlay_HandleGamepadEvent(&event);
  CHECK(SettingsOverlay_MenuInputDevice() == kInputClass_Keyboard);
  event.gbutton.which = id;
  SettingsOverlay_HandleGamepadEvent(&event);
  CHECK(SettingsOverlay_MenuInputDevice() == kInputClass_Gamepad);
  char hint[64];
  CHECK(OverlayMenuInput_Hint(hint, sizeof(hint), kMenuNav_Up, SettingsOverlay_MenuInputDevice()));
  CHECK(!strcmp(hint, "Y")); // Physical label of the rebound North button.
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "regional_profile_gameplay"));
  event.type = SDL_EVENT_GAMEPAD_BUTTON_UP;
  SettingsOverlay_HandleGamepadEvent(&event);
  CHECK(SettingsOverlay_MenuInputDevice() == kInputClass_Gamepad);
  CHECK(InputMap_State() == 0); /* Modal activity never holds game buttons. */
  /* Render every official interface locale with physical controller hints. */
  for (unsigned locale = 0; locale < kArUiLocale_Count; ++locale) {
    g_settings.interface_language = (int)locale;
    SettingsOverlay_Refresh();
    CHECK(SDL_RenderClear(renderer));
    SettingsOverlay_Render((ArRenderRectI){0, 0, surface->w, surface->h});
    CHECK(SDL_RenderPresent(renderer));
    const char *preview = getenv("AR_OVERLAY_HINT_TEST_BMP");
    if (preview && *preview) {
      char path[1024];
      const int n =
          snprintf(path, sizeof(path), "%s-%s.bmp", preview, ArUiCatalog_LocaleTag(locale));
      CHECK(n > 0 && (size_t)n < sizeof(path));
      if (n > 0 && (size_t)n < sizeof(path)) CHECK(SDL_SaveBMP(surface, path));
    }
  }
  const unsigned edits_before = s_region_edits;
  event.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
  event.gbutton.button = SDL_GAMEPAD_BUTTON_SOUTH;
  SettingsOverlay_HandleGamepadEvent(&event); // Review the preset.
  event.gbutton.button = SDL_GAMEPAD_BUTTON_EAST;
  SettingsOverlay_HandleGamepadEvent(&event); // Cancel, keeping the same row/tab.
  int tab = -1;
  CHECK(SettingsOverlay_GetTabState(&tab, NULL) && tab == kOverlayRegionPage_Presets);
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "regional_profile_gameplay"));
  CHECK(s_region_edits == edits_before && SettingsOverlay_IsOpen());
  SettingsOverlay_HandleKey(SDLK_F3, true, false);
  CHECK(SettingsOverlay_MenuInputDevice() == kInputClass_Keyboard);
  SettingsOverlay_HandleGamepadEvent(&event); // Back from Details, not the submenu.
  CHECK(SettingsOverlay_MenuInputDevice() == kInputClass_Gamepad);
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "regional_profile_gameplay"));
  CHECK(s_region_edits == edits_before && InputMap_State() == 0);
  SettingsOverlay_Close();
  SettingsOverlay_Open(); // Idle pad in Auto must not inherit the previous visit's device.
  CHECK(SettingsOverlay_MenuInputDevice() == kInputClass_Keyboard);
  g_settings.input_device = kInputDevice_Keyboard;
  CHECK(SettingsOverlay_MenuInputDevice() == kInputClass_Keyboard);
  g_settings.input_device = kInputDevice_Gamepad;
  CHECK(SettingsOverlay_MenuInputDevice() == kInputClass_Gamepad);
  event.type = SDL_EVENT_GAMEPAD_REMOVED;
  event.gdevice.which = id;
  InputMap_HandleEvent(&event);
  CHECK(SettingsOverlay_MenuInputDevice() == kInputClass_Keyboard);
  SettingsOverlay_Close();
  InputMap_Shutdown();
  SDL_DetachVirtualJoystick(id);
  SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
  SettingsOverlay_SetRegionalHooks(NULL);
  s_fake_region_active = false;
  g_settings = saved;
  SettingsOverlay_Refresh();
}

static void CheckMenuDeviceGateTruthTable(void) {
  const struct {
    int input_device;
    int gamepad_count;
    bool pad_input_active;
    bool gamepad_enabled;
    bool keyboard_active;
  } rows[] = {
      /* input_device,       pads, active, gamepad, keyboard */
      {kInputDevice_Auto, 0, false, false, true},    {kInputDevice_Auto, 1, false, true, true},
      {kInputDevice_Auto, 1, true, true, false},     {kInputDevice_Keyboard, 0, false, false, true},
      {kInputDevice_Keyboard, 2, true, false, true}, {kInputDevice_Gamepad, 1, false, true, false},
      {kInputDevice_Gamepad, 0, false, false, true},
  };
  for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
    bool pad = MenuGamepadOwns(rows[i].input_device, rows[i].gamepad_count);
    bool kbd = InputMap_ShouldAcceptKeyboard((InputDeviceMode)rows[i].input_device,
                                             rows[i].gamepad_count > 0, rows[i].pad_input_active);
    CHECK(pad == rows[i].gamepad_enabled);
    CHECK(kbd == rows[i].keyboard_active);
    /* At least one device is always active — never a total lockout. */
    CHECK(pad || kbd);
  }

  const uint32 keyboard = (1u << kInputAction_Up) | (1u << kInputAction_B);
  const uint32 gamepad = (1u << kInputAction_Right);
  CHECK(InputMap_ArbitrateState(kInputDevice_Auto, true, true, keyboard, gamepad) == gamepad);
  CHECK(InputMap_ArbitrateState(kInputDevice_Auto, true, false, keyboard, gamepad) == keyboard);
  CHECK(InputMap_ArbitrateState(kInputDevice_Gamepad, false, false, keyboard, gamepad) == keyboard);
}

static void CheckSteamDeckMenuInput(void) {
  const Settings saved = g_settings;
  g_settings.input_device = kInputDevice_Auto;
  for (int device = 0; device < kInputClass_Count; ++device)
    for (int action = 0; action < kInputAction_Count; ++action)
      g_settings.input_bind[device][action] = InputMap_DefaultBinding(action, device);
  CHECK(SDL_InitSubSystem(SDL_INIT_GAMEPAD));
  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  desc.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1;
  desc.vendor_id = 0x28DE;
  desc.product_id = 0x1205;
  desc.name = "Steam Deck";
  const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
  CHECK(id != 0);
  if (!id) {
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    g_settings = saved;
    return;
  }
  SDL_Event event = {.type = SDL_EVENT_GAMEPAD_ADDED};
  event.gdevice.which = id;
  InputMap_HandleEvent(&event);
  SettingsOverlay_Open();
  CHECK(InputMap_DeviceMode() == kInputDevice_Gamepad);
  CHECK(SettingsOverlay_MenuInputDevice() == kInputClass_Gamepad);
  CHECK(!InputMap_ShouldAcceptKeyboard(InputMap_DeviceMode(), true, false));
  int before = -1, after = -1;
  CHECK(SettingsOverlay_GetNavigationState(&before, NULL, NULL, NULL));
  event.gbutton.which = id;
  event.gbutton.button = SDL_GAMEPAD_BUTTON_DPAD_DOWN;
  for (int tap = 0; tap < 4; ++tap) {
    event.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
    CHECK(SettingsOverlay_HandleGamepadEvent(&event));
    event.type = SDL_EVENT_GAMEPAD_BUTTON_UP;
    CHECK(SettingsOverlay_HandleGamepadEvent(&event));
    CHECK(SettingsOverlay_GetNavigationState(&after, NULL, NULL, NULL));
    CHECK(after != before);
    before = after;
  }
  g_settings.input_device = kInputDevice_Keyboard;
  CHECK(SettingsOverlay_MenuInputDevice() == kInputClass_Keyboard);
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  CHECK(SettingsOverlay_GetNavigationState(&after, NULL, NULL, NULL));
  CHECK(after != before);
  SettingsOverlay_Close();
  InputMap_Shutdown();
  CHECK(SDL_DetachVirtualJoystick(id));
  SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
  g_settings = saved;
  SettingsOverlay_Refresh();
}

/* ── Layer editor harness ────────────────────────────────────────────────
 *
 * The overlay reaches the override table through injected hooks precisely so
 * this test can supply its own without linking diorama.c (which would drag in
 * the PPU and the SDL render path). These fakes are the whole reason the
 * indirection exists. */
static DioramaLayerOrderTable s_fake_layer_table;
static bool s_fake_room_live;
static uint8_t s_fake_group = 0x01; /* Fillmore */
static uint8_t s_fake_map = 0x02;   /* act 2, the reported room */
static uint8_t s_fake_section = kDioramaLayerSection_Room;
static int s_fake_saves;
static uint16_t s_fake_cgram[kSettingsOverlayLayerPaletteEntries];

static DioramaLayerOrderTable *FakeLayerTable(void) { return &s_fake_layer_table; }

static bool FakeLayerRoom(uint8_t *group, uint8_t *map, uint8_t *section) {
  if (!s_fake_room_live) return false;
  if (group) *group = s_fake_group;
  if (map) *map = s_fake_map;
  if (section) *section = s_fake_section;
  return true;
}

static bool FakeLayerSave(void) {
  s_fake_saves++;
  return true;
}

static bool FakeLayerPalette(uint16_t out_cgram[kSettingsOverlayLayerPaletteEntries]) {
  memcpy(out_cgram, s_fake_cgram, sizeof(s_fake_cgram));
  return true;
}

/* Drive the Layers section the way a player would: keys only, no direct calls
 * into the row model. What is asserted is the WIRING -- that a keypress reaches
 * the override table, that the cursor never rests on a caption, that the section
 * disappears without debug settings, and that an edit persists. The row model
 * itself is covered by tests/diorama_layer_editor_test.c. */
static void CheckLayerEditorSection(void) {
  SettingsOverlay_SetLayerEditorHooks(FakeLayerTable, FakeLayerRoom, FakeLayerSave);
  SettingsOverlay_SetLayerPaletteProvider(FakeLayerPalette);
  DioramaLayerOrder_ClearTable(&s_fake_layer_table);
  for (int i = 0; i < kSettingsOverlayLayerPaletteEntries; i++)
    s_fake_cgram[i] = (uint16_t)i;
  s_fake_room_live = true;
  s_fake_section = kDioramaLayerSection_Room;
  s_fake_saves = 0;

  /* THE GATE the feature was asked for: developer-only means the section is not
   * in the nav column at all for a player, not merely that its rows are. */
  g_settings.show_debug_settings = false;
  SettingsOverlay_Refresh();
  int total = -1;
  CHECK(SettingsOverlay_GetNavigationState(NULL, NULL, NULL, &total));
  CHECK(total == kPlayerSectionCount);

  /* Stepping DOWN from the last visible section must WRAP to the first, not walk
   * onto the hidden one. Asserted from the section above it, since a wrap that
   * landed on Layers would report an out-of-range position rather than 0.
   *
   * Without this the only evidence would be positional, and Layers is last -- so
   * its raw index and its visible position coincide and a MoveSection that
   * happily lands on a hidden section looks identical to one that skips it.
   *
   * Driven from the last PLAYER-visible section, which is the property under
   * test -- not that section's name. */
  NavToSection(kSection_System);
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  int wrapped = -1;
  CHECK(SettingsOverlay_GetNavigationState(&wrapped, NULL, NULL, &total));
  CHECK(wrapped == 0);
  CHECK(total == kPlayerSectionCount);
  /* UP from the first reaches System, not a hidden developer section. */
  CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
  CHECK(SettingsOverlay_GetNavigationState(&wrapped, NULL, NULL, NULL));
  CHECK(wrapped == kSection_System);

  /* The randomizer is gated at BOTH levels: its section is debug_only so the
   * nav column omits it (asserted by the count above), and its rows are
   * debug-only so nothing can surface them from another tab. Checked with the
   * flag still off, which is the state a player ships with. */
  CHECK(!Settings_IsMenuVisible(Settings_Find("rando_enable")));
  CHECK(!Settings_IsMenuVisible(Settings_Find("rando_statue_drops")));
  CHECK(!Settings_IsMenuVisible(Settings_Find("rando_lair_types")));
  CHECK(!Settings_IsMenuVisible(Settings_Find("death_heim_shuffle_order")));
  CHECK(!Settings_IsMenuVisible(Settings_Find("death_heim_seed")));
  CHECK(Settings_IsMenuVisible(Settings_Find("death_heim_roster")));

  g_settings.show_debug_settings = true;
  SettingsOverlay_Refresh();
  /* Production initializes the randomizer before the overlay can open. Give
   * this isolated menu test the same stable capability before asserting that
   * its master row is available. */
  {
    static uint8_t fake_rom[0x100000];
    CHECK(Randomizer_Init(fake_rom, (uint32_t)sizeof fake_rom));
  }
  CHECK(SettingsOverlay_GetNavigationState(NULL, NULL, NULL, &total));
  CHECK(total == kDebugSectionCount);
  /* ...and revealed by the same flag, so the gate is a switch and not a wall. */
  CHECK(Settings_IsMenuVisible(Settings_Find("rando_enable")));
  /* With debug on, DOWN from System reaches the first hidden section and one
   * more DOWN reaches the last -- which is what pins the reported ordinal to
   * the VISIBLE numbering that the nav column draws in. */
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  CHECK(SettingsOverlay_GetNavigationState(&wrapped, NULL, NULL, NULL));
  CHECK(wrapped == kSection_Randomizer);
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  CHECK(SettingsOverlay_GetNavigationState(&wrapped, NULL, NULL, NULL));
  CHECK(wrapped == kSection_Layers);

  /* The randomizer section has five tabs. Death Heim's independent recipe is
   * editable with the master off; the remaining recipes use its ROM snapshot. */
  NavToSection(kSection_Randomizer);
  {
    int tabs = 0;
    CHECK(SettingsOverlay_GetTabState(NULL, &tabs));
    CHECK(tabs == 5);
  }
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false)); /* into the rows */
  NavToTab(2);
  CHECK(!g_settings.rando_enable);
  RowToKey("death_heim_shuffle_order");
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.death_heim_shuffle_order);
  RowToKey("death_heim_seed");
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.death_heim_seed == 2);
  NavToTab(0);
  RowToKey("rando_enable");
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false)); /* master on */
  CHECK(g_settings.rando_enable);
  NavToTab(0);
  RowToKey("rando_seed");
  RowToKey("rando_reroll");
  RowToKey("rando_regional_action");
  RowToKey("rando_regional_towns");
  NavToTab(1);
  RowToKey("rando_enemy_hp");
  RowToKey("rando_enemy_types");
  NavToTab(3);
  RowToKey("rando_statue_drops");
  RowToKey("rando_statue_spots");
  NavToTab(4);
  RowToKey("rando_lair_spots");
  RowToKey("rando_lair_types");
  /* Turning the master back off must retract the gated rows, which is what
   * stops the menu offering edits that would do nothing. */
  NavToTab(0);
  RowToKey("rando_enable");
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  CHECK(!g_settings.rando_enable);
  CHECK(!Settings_IsAvailable(Settings_Find("rando_seed")));
  {
    RandomizerConfig saved = RandomizerConfig_Default();
    saved.enabled = true;
    saved.seed = 654321;
    saved.hp_percent = 200;
    CHECK(Randomizer_BindCampaign(&saved));
    CHECK(g_settings.rando_seed == 654321);
    CHECK(!Settings_IsAvailable(Settings_Find("rando_enable")) &&
          !Settings_IsAvailable(Settings_Find("rando_seed")));
    CHECK(Settings_SetLong(Settings_Find("rando_seed"), 7) == kSettingChange_Rejected);
    CHECK(Settings_SetLong(Settings_Find("rando_enable"), 0) == kSettingChange_Rejected);
    Randomizer_Reroll();
    CHECK(Randomizer_CurrentConfig().seed == 654321);
    CHECK(Settings_SetLong(Settings_Find("death_heim_seed"), 3) == kSettingChange_Applied);
    CHECK(g_settings.death_heim_seed == 3);
    Randomizer_ReleaseCampaign();
    CHECK(!g_settings.rando_enable);
  }
  /* Back out to the nav column so the sections below start where they expect. */
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));

  NavToSection(kSection_Layers);
  /* Tab 0 is Fillmore, which is where the fake room is. */
  NavToTab(0);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false)); /* open submenu */

  /* The cursor must never rest on the room caption, which is row 0 and is not
   * selectable -- so opening the submenu has already stepped past it onto a real
   * row. Asserted by name rather than by index. */
  CHECK(strcmp(SettingsOverlay_SelectedKey(), "") != 0);

  /* The list must contain NO row the editor does not own. Two ways it could:
   * the synthetic "Reset <section> defaults" row (which has no registry
   * categories to act on here), and a settings descriptor matched by row index
   * because SelectedDesc walked the registry. Walking the whole list and
   * requiring every row to report an editor-shaped key catches both -- an
   * off-by-one row past the end reports "" and a descriptor reports its own key,
   * neither of which is a plane token. */
  {
    int rows = 0;
    CHECK(SettingsOverlay_GetNavigationState(NULL, NULL, NULL, NULL));
    /* Step through more rows than any tab has, checking each landing. */
    for (int i = 0; i < 48; i++) {
      const char *key = SettingsOverlay_SelectedKey();
      CHECK(strcmp(key, "") != 0);
      CHECK(strcmp(key, "reset_section_defaults") != 0);
      /* Every editor key is a plane token, a "token.param", or the room reset. */
      const bool known = !strcmp(key, "layer_reset_room") ||
                         DioramaLayerOrder_PlaneFromToken(key) >= 0 || strchr(key, '.') != NULL;
      CHECK(known);
      if (Settings_Find(key)) CHECK(!"editor row matched a settings descriptor");
      rows++;
      CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
    }
    CHECK(rows == 48);
  }

  /* Cycle the water plane's shape. Navigating by name, because the row list's
   * shape changes with the active shape and a keypress count would break. */
  RowToKey("bg2hi");
  const int saves_before = s_fake_saves;
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(s_fake_saves > saves_before); /* the edit was persisted */
  const DioramaRoomOverride *room =
      DioramaLayerOrder_Find(&s_fake_layer_table, s_fake_group, s_fake_map);
  CHECK(room != NULL);
  CHECK(DioramaLayerOrder_RoomIsActive(room));
  /* One Right from FLAT is RAKE, and cycling a plane expands it -- so its depth
   * row now exists and is reachable. Both are contracts, not incidentals: the
   * expansion is what puts the parameters under the cursor after a change. */
  const DioramaPlaneOverride *water = &room->planes[kDioramaPlane_Bg2Hi];
  CHECK(DioramaLayerEditor_StrategyOfPlane(water) == kDioramaDepth_Rake);
  RowToKey("bg2hi.depth");
  /* Stepping the depth row moves the rake itself, not some other key. */
  const float rake_before = water->rake;
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(water->rake > rake_before);

  /* The menu's reset verb is SNES Y, whose kDefaults keyboard binding is A --
   * not SDLK_Y. Clearing the depth removes the SHAPE, since
   * a rake of zero is not a shape, so the plane reads FLAT again. */
  CHECK(SettingsOverlay_HandleKey(SDLK_A, true, false));
  CHECK(DioramaLayerEditor_StrategyOfPlane(water) == kDioramaDepth_Flat);

  /* Author two planes, then confirm the room reset clears both at once. */
  RowToKey("bg2hi");
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  RowToKey("bg1");
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(DioramaLayerOrder_RoomIsActive(room));

  RowToKey("layer_reset_room");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false)); /* confirm */

  /* A room with no overrides left must be INACTIVE, so Resolve returns the
   * built-in table and the unedited-game guarantee holds. */
  room = DioramaLayerOrder_Find(&s_fake_layer_table, s_fake_group, s_fake_map);
  CHECK(!room || !DioramaLayerOrder_RoomIsActive(room));

  /* Base BG1/BG2 expose a live 16x16 CGRAM picker. The selection stores the
   * index (not the sampled RGB), so palette animation remains live. Starting at
   * $00, Right, Right, Down lands on $12. */
  RowToKey("bg2");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  RowToKey("bg2.transparent");
  const int saves_before_palette = s_fake_saves;
  /* Opening and cancelling the picker is read-only: it must not consume one
   * of the bounded room override slots before a colour is confirmed. */
  CHECK(!DioramaLayerOrder_Find(&s_fake_layer_table, s_fake_group, s_fake_map));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(!DioramaLayerOrder_Find(&s_fake_layer_table, s_fake_group, s_fake_map));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  room = DioramaLayerOrder_Find(&s_fake_layer_table, s_fake_group, s_fake_map);
  const DioramaPlaneOverride *filled = room ? &room->planes[SR_PPU_OVERLAY_BG2] : NULL;
  CHECK(filled && filled->set_transparent_fill);
  CHECK(filled && filled->transparent_fill_kind == kDioramaTransparentFill_Cgram);
  CHECK(filled && filled->transparent_fill_cgram == 0x12);
  CHECK(s_fake_saves > saves_before_palette);
  CHECK(SettingsOverlay_HandleKey(SDLK_A, true, false));
  room = DioramaLayerOrder_Find(&s_fake_layer_table, s_fake_group, s_fake_map);
  CHECK(room == NULL); /* clearing the final key recycles the bounded slot */

  /* The production room hook also carries a camera-local section. Edits while
   * that section is live must land in its refining record, never the base room. */
  s_fake_section = kDioramaLayerSection_AitosWaterfall;
  RowToKey("backdrop");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false)); /* expand */
  RowToKey("backdrop.source");
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  const DioramaRoomOverride *scoped =
      DioramaLayerOrder_FindSection(&s_fake_layer_table, s_fake_group, s_fake_map, s_fake_section);
  CHECK(scoped != NULL);
  CHECK(scoped && scoped->planes[kDioramaPlane_Backdrop].set_source);
  CHECK(scoped && scoped->planes[kDioramaPlane_Backdrop].source ==
                      DioramaLayerOrder_ActionBgSource(0x01, 0x01, 1));
  room = DioramaLayerOrder_Find(&s_fake_layer_table, s_fake_group, s_fake_map);
  CHECK(!room || !DioramaLayerOrder_RoomIsActive(room));

  /* Left in a scoped section authors OFF, rather than merely clearing the
   * local key and exposing an inherited base-room fill again. */
  DioramaRoomOverride *base =
      DioramaLayerOrder_FindOrAdd(&s_fake_layer_table, s_fake_group, s_fake_map);
  CHECK(base != NULL);
  if (base) {
    base->planes[SR_PPU_OVERLAY_BG2].set_transparent_fill = true;
    base->planes[SR_PPU_OVERLAY_BG2].transparent_fill_kind = kDioramaTransparentFill_Black;
  }
  RowToKey("bg2");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  RowToKey("bg2.transparent");
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  scoped =
      DioramaLayerOrder_FindSection(&s_fake_layer_table, s_fake_group, s_fake_map, s_fake_section);
  CHECK(scoped && scoped->planes[SR_PPU_OVERLAY_BG2].set_transparent_fill);
  CHECK(scoped &&
        scoped->planes[SR_PPU_OVERLAY_BG2].transparent_fill_kind == kDioramaTransparentFill_None);
  DioramaTransparentFill effective_fill = kDioramaTransparentFill_Black;
  uint8_t effective_cgram = 0xff;
  CHECK(DioramaLayerOrder_ResolveTransparentFill(&s_fake_layer_table, s_fake_group, s_fake_map,
                                                 s_fake_section, SR_PPU_OVERLAY_BG2,
                                                 &effective_fill, &effective_cgram));
  CHECK(effective_fill == kDioramaTransparentFill_None);
  RowToKey("layer_reset_room");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!DioramaLayerOrder_FindSection(&s_fake_layer_table, s_fake_group, s_fake_map,
                                       s_fake_section));
  DioramaLayerOrder_ResetRoom(&s_fake_layer_table, s_fake_group, s_fake_map);
  s_fake_section = kDioramaLayerSection_Room;

  /* The final Layers tab is a separate, session-only action-BG tuner. It uses
   * the live canonical plan even when Diorama itself is not the provider, and
   * must never write diorama-layers.ini through the hooks above. */
  {
    ActionBgPlan canonical;
    ActionBgPlan_InitNative(&canonical);
    canonical.layer[0].role = kActionBgLayerRole_Playfield;
    canonical.layer[0].source = kActionBgSource_WorldMap;
    canonical.layer[0].world_width = 4096;
    canonical.layer[0].world_height = 512;
    canonical.layer[0].default_edge = kActionBgEdge_LiveWorld;
    canonical.layer[1].role = kActionBgLayerRole_Backdrop;
    canonical.layer[1].source = kActionBgSource_AuthenticViewport;
    canonical.layer[1].world_width = 256;
    canonical.layer[1].world_height = 256;
    canonical.layer[1].default_edge = kActionBgEdge_Mirror;
    canonical.layer[1].vertical_extent = (ActionBgVerticalExtent){
        .mode = kActionBgExtent_Fixed,
        .top = 8,
        .bottom = 12,
    };
    ActionBgTuner_ResetSession();
    CHECK(ActionBgTuner_ObservePlan(1, 1, &canonical, (ActionBgTunerLimits){120, 120, 32, 32}));
    const int saves_before_bg_tuner = s_fake_saves;
    NavToTab(kDioramaEditorLevelCount);
    RowToKey("bg_tuner.apply");
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
    CHECK(ActionBgTuner_DraftEnabled());
    RowToKey("bg2");
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    RowToKey("bg2.ignore_side_bounds");
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
    ActionBgPlan unbounded = canonical;
    CHECK(ActionBgTuner_ApplyDraft(&unbounded));
    CHECK(unbounded.layer[1].horizontal_extent.mode == kActionBgExtent_Available);
    RowToKey("bg2.ignore_vertical_bounds");
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
    unbounded = canonical;
    CHECK(ActionBgTuner_ApplyDraft(&unbounded));
    CHECK(unbounded.layer[1].vertical_extent.mode == kActionBgExtent_Available);
    CHECK(SettingsOverlay_HandleKey(SDLK_A, true, false));
    RowToKey("bg2.ignore_side_bounds");
    CHECK(SettingsOverlay_HandleKey(SDLK_A, true, false));
    RowToKey("bg2.horizontal");
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
    RowToKey("bg2.left");
    CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
    ActionBgPlan applied = canonical;
    CHECK(ActionBgTuner_ApplyDraft(&applied));
    CHECK(applied.layer[1].horizontal_extent.mode == kActionBgExtent_Fixed);
    CHECK(applied.layer[1].horizontal_extent.left == 116);
    RowToKey("bg_tuner.guides");
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
    CHECK(ActionBgTuner_GuidesEnabled());
    CHECK(SettingsOverlay_HandleKey(SDLK_A, true, false));
    CHECK(!ActionBgTuner_GuidesEnabled());
    RowToKey("bg_tuner.reset");
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    CHECK(!ActionBgTuner_DraftEnabled());
    CHECK(s_fake_saves == saves_before_bg_tuner);
  }

  /* A level the player is not in explains itself rather than editing something.
   * Bloodpool is tab 1; the fake room is Fillmore. */
  NavToTab(1);
  const int saves_at_foreign = s_fake_saves;
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(s_fake_saves == saves_at_foreign); /* nothing authored */

  /* And with no room live at all, no tab edits anything. */
  NavToTab(0);
  s_fake_room_live = false;
  const int saves_offline = s_fake_saves;
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(s_fake_saves == saves_offline);
  s_fake_room_live = true;

  /* Turning debug settings off while standing IN the editor must move focus out
   * rather than leave the cursor on a hidden section. */
  g_settings.show_debug_settings = false;
  SettingsOverlay_Refresh();
  int selected = -1;
  CHECK(SettingsOverlay_GetNavigationState(&selected, NULL, NULL, &total));
  CHECK(selected != kSection_Layers);
  CHECK(total == kPlayerSectionCount);
  g_settings.show_debug_settings = true;
  SettingsOverlay_Refresh();

  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false)); /* leave submenu */
  /* Leave no hooks behind: later blocks drive other sections. */
  SettingsOverlay_SetLayerEditorHooks(NULL, NULL, NULL);
  SettingsOverlay_SetLayerPaletteProvider(NULL);
  ActionBgTuner_ResetSession();
}

static void CheckPerformanceOverlay(ArRenderDevice *device, SDL_Renderer *renderer,
                                    SDL_Surface *surface) {
  PerformanceSnapshot sample = {.revision = 1,
                                .ready = true,
                                .fps = 40,
                                .frame_mean_ms = 25,
                                .frame_p95_ms = 27,
                                .frame_max_ms = 29};
  sample.context = (PerformanceContext){
      .scene = kPerformanceScene_World, .width = surface->w, .height = surface->h, .map_number = 9};
  for (int i = 0; i < kPerformanceStage_Count; i++)
    sample.stages[i] = (PerformanceValue){.mean_ms = .25, .maximum_ms = .5, .calls = 40};
  const ArRenderExtentI output = {surface->w, surface->h};
  for (int level = 0; level <= 2; level++) {
    CHECK(SDL_SetRenderLogicalPresentation(renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED));
    CHECK(SDL_SetRenderViewport(renderer, NULL));
    CHECK(SDL_SetRenderClipRect(renderer, NULL));
    SDL_SetRenderDrawColor(renderer, 32, 24, 16, 255);
    CHECK(SDL_RenderClear(renderer));
    CHECK(PerformanceOverlay_Render(device, &sample, level, output));
    CHECK(SDL_RenderPresent(renderer));
    PerformanceOverlayModel model;
    PerformanceOverlay_Build(&sample, level, output, &model);
    int changed = 0, glyph = 0;
    for (int y = 0; y < surface->h; y++)
      for (int x = 0; x < surface->w; x++) {
        Uint8 r, g, b, a;
        CHECK(SDL_ReadSurfacePixel(surface, x, y, &r, &g, &b, &a));
        if (r == 32 && g == 24 && b == 16) continue;
        changed++;
        glyph += r > 128 && g > 128 && b > 128;
        CHECK(x >= model.panel.x && x < model.panel.x + model.panel.w);
        CHECK(y >= model.panel.y && y < model.panel.y + model.panel.h);
      }
    CHECK(level ? changed > 100 && glyph > 30 : changed == 0);
  }
  const char *preview = getenv("AR_PERFORMANCE_OVERLAY_PREVIEW");
  if (preview && *preview) CHECK(SDL_SaveBMP(surface, preview));
  PerformanceOverlay_Reset(device);
}

static uint64_t CheckRegionBadges(ArRenderDevice *device, SDL_Renderer *renderer,
                                  SDL_Surface *surface, bool capture) {
  if (!surface || surface->w < 448 || surface->h < 88) {
    CHECK(surface && surface->w >= 448 && surface->h >= 88);
    return 0;
  }
  const SettingsOverlayArtwork *art = SettingsOverlayArtwork_Get();
  CHECK(ArRenderTexture_IsValid(art->region_badges));
  CHECK(ArRenderDevice_UseOutputCoordinates(device));
  CHECK(ArRenderDevice_Clear(device, (ArRenderColorF){0.04f, 0.06f, 0.10f, 1}));
  static const char *labels[] = {"US", "JAPAN", "EUROPE", "CUSTOM"};
  for (int badge = 0; badge < kOverlayRegionBadge_Count; ++badge) {
    const ArRenderRectF source = {(float)(badge * kRegionBadgeWidth), 0, kRegionBadgeWidth,
                                  kRegionBadgeHeight};
    const ArRenderRectF destination = {(float)(8 + badge * 112), 8, 96, 64};
    CHECK(ArRenderDevice_DrawTexture(device, art->region_badges, &source, &destination));
    for (unsigned i = 0; labels[badge][i]; ++i) {
      unsigned ch = (unsigned char)labels[badge][i];
      ArRenderRectF glyph = {(float)((ch % 16) * 8), (float)((ch / 16) * 8), 8, 8};
      ArRenderRectF cell = {(float)(8 + badge * 112 + i * 8), 80, 8, 8};
      CHECK(ArRenderDevice_DrawTexture(device, art->fonts[kText_Normal], &glyph, &cell));
    }
  }
  CHECK(SDL_RenderPresent(renderer));
  /* Include every pixel in the magnified badges; compare before/after device
   * reset below. Check characteristic colors as well, not just nonempty art. */
  uint64_t hash = UINT64_C(14695981039346656037);
  for (int y = 8; y < 72; ++y) {
    const uint32_t *row = (const uint32_t *)((const uint8_t *)surface->pixels + y * surface->pitch);
    for (int x = 8; x < 440; ++x) {
      hash ^= row[x];
      hash *= UINT64_C(1099511628211);
    }
  }
  const uint32_t *flag_row =
      (const uint32_t *)((const uint8_t *)surface->pixels + (8 + 7 * 4) * surface->pitch);
  CHECK(flag_row[8 + 20 * 4] == 0xffff0000u);       /* US red stripe */
  CHECK(flag_row[8 + 112 + 11 * 4] == 0xffff0000u); /* Japanese disc */
  CHECK(flag_row[8 + 112 + 3 * 4] == 0xffffffffu);  /* Japanese field */
  CHECK(flag_row[8 + 224 + 2 * 4] == 0xff3152a4u);  /* European field */
  if (capture) {
    const char *preview = getenv("AR_OVERLAY_REGION_BADGES_BMP");
    if (preview && *preview) CHECK(SDL_SaveBMP(surface, preview));
  }
  return hash;
}

static int slot_start_calls;
static bool slot_start_succeeds, slot_fixture_full, slot_fixture_prepared, slot_fixture_unavailable;
static bool slot_fixture_randomized = true;
static uint32_t slot_fixture_seed = 678901;
static unsigned slot_draft_calls;
static uint64_t slot_active_fingerprint = 111;
static uint64_t slot_empty_fingerprint = 222;
static ArRegionalSession slot_started_draft;
static SaveFileDialogResult slot_file_choice = kSaveFileDialog_Selected;
static int slot_file_choices, slot_file_cancels;
static bool slot_file_success = true;
static bool slot_edit_success = true;
static bool FakeSlotApplyEdits(SettingAction action, SaveError *error) {
  CHECK(!g_settings.save_edit_armed); /* Confirmation authorizes this edit alone. */
  CHECK(action == kSettingAction_SaveApplySession || action == kSettingAction_SaveApplyPersist ||
        action == kSettingAction_SaveApplyRestart);
  ++s_action_calls;
  s_action_desc = Settings_Find(action == kSettingAction_SaveApplyPersist ? "save_apply_persist"
                          : action == kSettingAction_SaveApplyRestart ? "save_apply_restart"
                                                                       : "save_apply_session");
  if (!slot_edit_success)
    snprintf(error->message, sizeof(error->message), "Save fixture rejected the edit.");
  if (slot_edit_success && action == kSettingAction_SaveApplyRestart) SettingsOverlay_Close();
  return slot_edit_success;
}
static bool FakeSlotChooseFile(SettingAction action, SaveError *error) {
  (void)action;
  (void)error;
  ++slot_file_choices;
  return true;
}
static SaveFileDialogResult FakeSlotPollFile(char *path, size_t capacity, SaveError *error) {
  if (slot_file_choice == kSaveFileDialog_Selected)
    snprintf(path, capacity, "%s", "/chosen/日本語 campaign.arsave");
  if (slot_file_choice == kSaveFileDialog_Failed)
    snprintf(error->message, sizeof(error->message), "%s", "Picker fixture failed.");
  return slot_file_choice;
}
static void FakeSlotCancelFile(void) { ++slot_file_cancels; }
static bool FakeSlotFileAction(SettingAction action, const char *path, SaveError *error) {
  CHECK(!strcmp(path, "/chosen/日本語 campaign.arsave"));
  s_action_calls++;
  s_action_desc =
      Settings_Find(action == kSettingAction_SaveImport           ? "save_import"
                    : action == kSettingAction_SaveExportCampaign ? "save_export_campaign"
                    : action == kSettingAction_SaveExportSrm      ? "save_export_srm"
                                                                  : "save_export_ini");
  if (!slot_file_success)
    snprintf(error->message, sizeof(error->message), "Export fixture failed.");
  return slot_file_success;
}
static bool FakeSlotsScan(SaveSlotCollection *out) {
  *out = (SaveSlotCollection){.active = 0, .writable = true};
  out->slots[0] = (SaveSlotDetails){
      .state = kSaveSlot_Ready,
      .fingerprint = slot_active_fingerprint,
      .saved_at = 1790270000,
      .summary = {.name = "ASTRA", .level = 5, .acts_cleared = 3, .death_heim = 0}};
  out->slots[0].randomizer = RandomizerConfig_Default();
  for (int i = 1; i < kSaveSlotCount; ++i)
    out->slots[i] =
        (SaveSlotDetails){.state = kSaveSlot_Empty, .fingerprint = slot_empty_fingerprint};
  out->slots[2] = out->slots[0];
  snprintf(out->slots[2].summary.name, sizeof(out->slots[2].summary.name), "LUNA");
  out->slots[2].summary.level = 10;
  out->slots[2].summary.acts_cleared = 8;
  out->slots[2].randomizer.enabled = slot_fixture_randomized;
  out->slots[2].randomizer.seed = slot_fixture_seed;
  CHECK(ArRegionalProfiles_Expand(&out->slots[0].regions.requested, kArRegionalProfile_Gameplay,
                                  kArRegionalSource_Japan, &out->slots[2].regions.requested));
  out->slots[2].regions.effective = out->slots[2].regions.requested;
  for (int i = 0; i < kSaveSlotCount; ++i)
    if (out->slots[i].state == kSaveSlot_Ready) {
      ActRaiserRegionalRulesView *view = &out->slots[i].regions;
      CHECK(ArRegionalProfiles_Describe(&view->requested, view->profiles));
      CHECK(ArRegionalProfiles_Describe(&view->effective, view->active_profiles));
      ActRaiserRegionalSettings_DescribeChoices(&view->requested, &view->effective, view->choices);
    }
  if (slot_fixture_prepared) {
    out->slots[1].prepared = true;
    out->slots[1].regions = out->slots[2].regions;
    out->slots[1].randomizer = out->slots[2].randomizer;
  }
  if (slot_fixture_full)
    for (int i = 1; i < kSaveSlotCount; ++i)
      out->slots[i] = out->slots[0];
  if (slot_fixture_unavailable) out->slots[1].state = kSaveSlot_Unavailable;
  return true;
}
static bool FakeSlotDraft(unsigned slot, ArRegionalSession *out, SaveError *error) {
  (void)error;
  *out = (ArRegionalSession){.slot = slot, .campaign = {7}, .revision = 1};
  ++slot_draft_calls;
  out->randomizer = RandomizerConfig_Default();
  out->randomizer.seed = 42;
  if (slot_fixture_prepared) {
    out->randomizer.enabled = slot_fixture_randomized;
    out->randomizer.seed = slot_fixture_seed;
  }
  return true;
}
static bool FakeSlotView(const ArRegionalSession *draft, ActRaiserRegionalRulesView *out) {
  *out = (ActRaiserRegionalRulesView){.requested = draft->requested,
                                      .effective = draft->effective,
                                      .new_game = true,
                                      .editable = true,
                                      .revision = draft->revision};
  memcpy(out->campaign, draft->campaign, sizeof(out->campaign));
  if (!ArRegionalProfiles_Describe(&out->requested, out->profiles) ||
      !ArRegionalProfiles_Describe(&out->effective, out->active_profiles))
    return false;
  ActRaiserRegionalSettings_DescribeChoices(&out->requested, &out->effective, out->choices);
  return true;
}
static bool FakeSlotStart(unsigned slot, uint64_t fingerprint, const ArRegionalSession *draft,
                          SaveError *error) {
  CHECK(slot == 1 && fingerprint == slot_empty_fingerprint && draft);
  ++slot_start_calls;
  if (draft) slot_started_draft = *draft;
  if (!slot_start_succeeds) {
    slot_empty_fingerprint = 333;
    snprintf(error->message, sizeof(error->message), "Fixture write failed; source retained.");
    return false;
  }
  SettingsOverlay_CloseForLifecycle();
  return true;
}
static void SlotReviewFrame(SDL_Renderer *renderer, SDL_Surface *surface, const char *name) {
  const char *directory = getenv("AR_SAVE_SLOTS_REVIEW_DIR");
  if (!renderer || !directory) return;
  SDL_SetRenderDrawColor(renderer, 12, 22, 34, 255);
  CHECK(SDL_RenderClear(renderer));
  SettingsOverlay_Render((ArRenderRectI){0, 0, surface->w, surface->h});
  CHECK(SDL_RenderPresent(renderer));
  char path[1024];
  snprintf(path, sizeof(path), "%s/%s.bmp", directory, name);
  CHECK(SDL_SaveBMP(surface, path));
}
static bool TitleHintDraws(SDL_Renderer *renderer, SDL_Surface *surface, bool prompt) {
  CHECK(SDL_SetRenderLogicalPresentation(renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED));
  CHECK(SDL_SetRenderViewport(renderer, NULL));
  CHECK(SDL_SetRenderClipRect(renderer, NULL));
  CHECK(SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255));
  CHECK(SDL_RenderClear(renderer));
  SettingsOverlay_RenderTitleHint(prompt, (ArRenderExtentI){surface->w, surface->h}, NULL);
  CHECK(SDL_RenderPresent(renderer));
  for (int y = 0; y < surface->h / 8; ++y) {
    for (int x = 0; x < surface->w; ++x) {
      Uint8 r, g, b, a;
      CHECK(SDL_ReadSurfacePixel(surface, x, y, &r, &g, &b, &a));
      if (r || g || b) return true;
    }
  }
  return false;
}

static void TestFirstSaveSetup(const char *settings_path, SDL_Renderer *renderer,
                               SDL_Surface *surface) {
  SettingsOverlay_Close();
  Settings_Init();
  const SettingsOverlaySaveSlotHooks hooks = {
      .scan = FakeSlotsScan, .draft = FakeSlotDraft, .view = FakeSlotView, .start = FakeSlotStart};
  SettingsOverlay_SetSaveSlotHooks(&hooks);
  CHECK(SettingsOverlay_BeginSaveSetup());
  CHECK(OverlayTouch_SaveSetupRequired());
  g_settings.reduced_motion = true;  /* Deterministic first frame, no fade. */
  SettingsOverlay_ArmTitleHint();
  if (renderer) CHECK(!TitleHintDraws(renderer, surface, true));
  CHECK(!g_settings.settings_shortcut_used);
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_list"));
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_RETURN, true, false));
  CHECK(strcmp(SettingsOverlay_SelectedKey(), "slot_list"));
  CHECK(SettingsOverlay_HandleKey(SDLK_ESCAPE, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_list"));
  CHECK(SettingsOverlay_HandleKey(SDLK_F1, true, false));
  CHECK(SettingsOverlay_IsOpen());
  NavToSection(kSection_Video);
  CHECK(SettingsOverlay_HandleKey(SDLK_RETURN, true, false));
  SettingsOverlay_Close(); /* direct host shortcut, from inside a submenu */
  CHECK(SettingsOverlay_IsOpen());
  NavToSection(kSection_System);
  NavToTab(0);
  CHECK(SettingsOverlay_HandleKey(SDLK_RETURN, true, false));
  RowToKey("exit_desktop");
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  OverlayTouch_Close();
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_list"));
  OverlayTouch_Close();
  CHECK(SettingsOverlay_IsOpen());
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_list"));
  CHECK(SettingsOverlay_HandleKey(SDLK_A, true, false));
  RowToKey("save_import");
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_list"));
  CHECK(!g_settings.settings_shortcut_used);
  SettingsOverlay_CloseForLifecycle();
  CHECK(!SettingsOverlay_IsOpen());
  SettingsOverlay_SetSaveSlotHooks(NULL);
  if (renderer) {
    CHECK(!TitleHintDraws(renderer, surface, false));
    CHECK(TitleHintDraws(renderer, surface, true));
    CHECK(!TitleHintDraws(renderer, surface, false));
    CHECK(!TitleHintDraws(renderer, surface, true));  /* Once per session. */
  }
  SettingsOverlay_OpenFromInput();
  CHECK(g_settings.settings_shortcut_used);
  SettingsOverlay_Close();
  CHECK(!SettingsOverlay_IsOpen());
  Settings_InitWithFile(settings_path);
  CHECK(g_settings.settings_shortcut_used);
  SettingsOverlay_ArmTitleHint();
  if (renderer) CHECK(!TitleHintDraws(renderer, surface, true));
  Settings_ResetCategory(kSettingCat_Display);
  CHECK(g_settings.settings_shortcut_used);
}

static void TestSaveSlotMenu(SDL_Renderer *renderer, SDL_Surface *surface) {
  SettingsOverlay_Close();
  Settings_Init();
  g_settings.show_debug_settings = true;
  const SettingsOverlaySaveSlotHooks hooks = {
      .scan = FakeSlotsScan, .draft = FakeSlotDraft, .view = FakeSlotView, .start = FakeSlotStart};
  SettingsOverlay_SetSaveSlotHooks(&hooks);
  SettingsOverlay_Open();
  NavToSection(kSection_Save);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false)); /* Direct entry, no Actions tab. */
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_list"));
  CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_advanced"));
  SlotReviewFrame(renderer, surface, "slots-advanced-button");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  RowToKey("save_export_srm");
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_advanced"));
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  SlotReviewFrame(renderer, surface, "slots-summary");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_use"));
  SlotReviewFrame(renderer, surface, "slots-focus");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!slot_start_calls); /* active occupied slot */
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(SettingsOverlay_IsOpen()); /* Back returns to the settings overlay */
  CHECK(SettingsOverlay_OpenSaveSlots(true));
  int original_seed = g_settings.rando_seed;
  bool original_enabled = g_settings.rando_enable;
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_type"));
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_seed"));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
  SlotReviewFrame(renderer, surface, "slots-seed");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_seed"));
  RowToKey("slot_options");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "rando_regional_action"));
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_W, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "rando_enemy_hp"));
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  SlotReviewFrame(renderer, surface, "slots-options");
  CHECK(SettingsOverlay_HandleKey(SDLK_F3, true, false));
  SlotReviewFrame(renderer, surface, "slots-option-help");
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_options"));
  /* Returning to the list and reopening this draft must not reroll its seed. */
  unsigned drafts_before = slot_draft_calls;
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(slot_draft_calls == drafts_before);
  RowToKey("slot_regions");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_regions"));
  RowToKey("slot_start");
  SlotReviewFrame(renderer, surface, "slots-new-game");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_confirm"));
  SlotReviewFrame(renderer, surface, "slots-confirm");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!slot_start_calls); /* Cancel is default */
  CHECK(SettingsOverlay_IsOpen() && !strcmp(SettingsOverlay_SelectedKey(), "slot_start"));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(slot_start_calls == 1 && SettingsOverlay_IsOpen());
  CHECK(slot_started_draft.randomizer.enabled && slot_started_draft.randomizer.seed == 100000042);
  CHECK(slot_started_draft.randomizer.regional_action &&
        slot_started_draft.randomizer.hp_percent == 101);
  CHECK(g_settings.rando_seed == original_seed && g_settings.rando_enable == original_enabled);
  slot_start_succeeds = true;
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(slot_start_calls == 2 && !SettingsOverlay_IsOpen());
  /* Prepared campaigns remain distinct from truly free slots; reopening one
   * preserves its recipe even from the ordinary (non-randomizer) entry. */
  slot_fixture_prepared = true;
  g_settings.show_debug_settings = false;
  SettingsOverlay_Open();
  CHECK(SettingsOverlay_OpenSaveSlots(false));
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  SlotReviewFrame(renderer, surface, "slots-prepared");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_regions"));
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_start"));
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(),
                "slot_regions")); /* No hidden type/seed/options rows. */
  RowToKey("slot_start");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  SlotReviewFrame(renderer, surface, "slots-prepared-confirm-debug-off");
  CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(slot_start_calls == 3);
  CHECK(slot_started_draft.randomizer.enabled && slot_started_draft.randomizer.seed == 678901);
  SettingsOverlay_Close();
  slot_fixture_prepared = false;
  slot_fixture_full = true;
  g_settings.show_debug_settings = true;
  SettingsOverlay_Open();
  CHECK(SettingsOverlay_OpenSaveSlots(true));
  SlotReviewFrame(renderer, surface, "slots-full");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_use"));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(slot_start_calls == 3);
  SettingsOverlay_Close();
  slot_fixture_full = false;
  slot_fixture_unavailable = true;
  SettingsOverlay_Open();
  CHECK(SettingsOverlay_OpenSaveSlots(false));
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(slot_start_calls == 3);
  SlotReviewFrame(renderer, surface, "slots-unavailable");
  SettingsOverlay_Close();
  slot_fixture_unavailable = false;
  slot_empty_fingerprint = 222;
  SettingsOverlay_SetSaveSlotHooks(NULL);
}

/* A child menu can open from any settings section. Advanced temporarily uses
 * Save rows, but leaving the slot menu must recover the original tab and row. */
static void TestSaveSlotParentNavigation(void) {
  SettingsOverlay_Close();
  Settings_Init();
  const SettingsOverlaySaveSlotHooks hooks = {.scan = FakeSlotsScan};
  SettingsOverlay_SetSaveSlotHooks(&hooks);
  SettingsOverlay_Open();
  NavToSection(kSection_Video);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  NavToTab(1);
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  char parent_key[128];
  snprintf(parent_key, sizeof(parent_key), "%s", SettingsOverlay_SelectedKey());
  int parent_section = -1, parent_tab = -1;
  CHECK(SettingsOverlay_GetNavigationState(&parent_section, NULL, NULL, NULL));
  CHECK(SettingsOverlay_GetTabState(&parent_tab, NULL));
  for (int advanced = 0; advanced < 2; ++advanced) {
    CHECK(SettingsOverlay_OpenSaveSlots(false));
    if (advanced) {
      CHECK(SettingsOverlay_HandleKey(SDLK_A, true, false));
      RowToKey("save_export_srm");
      CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
      CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_list"));
    }
    CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
    CHECK(SettingsOverlay_IsOpen());
    CHECK(!strcmp(SettingsOverlay_SelectedKey(), parent_key));
    int section = -1, tab = -1;
    CHECK(SettingsOverlay_GetNavigationState(&section, NULL, NULL, NULL));
    CHECK(SettingsOverlay_GetTabState(&tab, NULL));
    CHECK(section == parent_section && tab == parent_tab);
  }
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(SettingsOverlay_IsOpen()); /* Restored submenu backs out to navigation. */
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(!SettingsOverlay_IsOpen());
  SettingsOverlay_SetSaveSlotHooks(NULL);
}

static uint64_t MenuFrameHash(SDL_Renderer *renderer, SDL_Surface *surface, bool preparing_voxel) {
  CHECK(SDL_SetRenderDrawColor(renderer, 12, 22, 34, 255));
  CHECK(SDL_RenderClear(renderer));
  const ArRenderRectI viewport = {0, 0, surface->w, surface->h};
  if (preparing_voxel) {
    SettingsOverlay_RenderVoxelPreparation(viewport, (ArRenderExtentI){surface->w, surface->h});
  } else {
    SettingsOverlay_Render(viewport);
  }
  CHECK(SDL_RenderPresent(renderer));
  uint64_t hash = UINT64_C(14695981039346656037);
  const uint8_t *pixels = surface->pixels;
  for (int i = 0; i < surface->pitch * surface->h; ++i) {
    hash ^= pixels[i];
    hash *= UINT64_C(1099511628211);
  }
  return hash;
}

static uint64_t SlotFrameHash(SDL_Renderer *renderer, SDL_Surface *surface) {
  return MenuFrameHash(renderer, surface, false);
}

static void CheckStickTester(SDL_Renderer *renderer, SDL_Surface *surface) {
  CHECK(SDL_InitSubSystem(SDL_INIT_GAMEPAD));
  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.naxes = SDL_GAMEPAD_AXIS_RIGHTY + 1;
  desc.axis_mask = (1u << desc.naxes) - 1;
  desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  desc.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1;
  const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
  CHECK(id != 0);
  if (!id) {
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    return;
  }

  const Settings saved = g_settings;
  g_settings.input_stick_as_dpad = true;
  g_settings.input_analog_angel = true;
  g_settings.input_stick_deadzone = 35;
  g_settings.input_cam_deadzone = 12;
  NavToSection(kSection_Controls);
  NavToTab(0);
  CHECK(SettingsOverlay_HandleKey(SDLK_RETURN, true, false));
  RowToKey("input_test_sticks");
  CHECK(SettingsOverlay_HandleKey(SDLK_RETURN, true, false));
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_StickTester);

  InputStickSample left, right;
  InputMap_GetStickSamples(&left, &right);
  CHECK(!left.available && !right.available);
  SDL_Event event = {.type = SDL_EVENT_GAMEPAD_ADDED};
  event.gdevice.which = id;
  InputMap_HandleEvent(&event);
  InputMap_GetStickSamples(&left, &right);
  CHECK(left.available && right.available);
  const uint64_t centered = renderer ? MenuFrameHash(renderer, surface, false) : 0;

  event.gaxis = (SDL_GamepadAxisEvent){.type = SDL_EVENT_GAMEPAD_AXIS_MOTION, .which = id,
                                     .axis = SDL_GAMEPAD_AXIS_LEFTY, .value = 9000};
  InputMap_ObserveStickMotion(&event);
  CHECK(SettingsOverlay_HandleGamepadEvent(&event));
  event.gaxis.axis = SDL_GAMEPAD_AXIS_LEFTX;
  InputMap_ObserveStickMotion(&event);
  CHECK(SettingsOverlay_HandleGamepadEvent(&event));
  event.gaxis.axis = SDL_GAMEPAD_AXIS_RIGHTX;
  event.gaxis.value = -8192;
  InputMap_ObserveStickMotion(&event);
  CHECK(SettingsOverlay_HandleGamepadEvent(&event));
  InputMap_GetStickSamples(&left, &right);
  CHECK(left.x == 9000 && left.y == 9000 && right.x == -8192);
  CHECK(left.deadzone_percent == 35 && right.deadzone_percent == 12);
  CHECK(left.radial && !right.radial && left.outside_deadzone && right.outside_deadzone);
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_StickTester);
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "input_test_sticks"));
  if (renderer) CHECK(MenuFrameHash(renderer, surface, false) != centered);

  event.gbutton = (SDL_GamepadButtonEvent){.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN, .which = id,
                                         .button = SDL_GAMEPAD_BUTTON_SOUTH};
  CHECK(SettingsOverlay_HandleGamepadEvent(&event));
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Section);
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "input_test_sticks"));
  CHECK(SettingsOverlay_HandleKey(SDLK_RETURN, true, false));
  event.gdevice = (SDL_GamepadDeviceEvent){.type = SDL_EVENT_GAMEPAD_REMOVED, .which = id};
  InputMap_HandleEvent(&event);
  InputMap_GetStickSamples(&left, &right);
  CHECK(!left.available && !right.available && left.y == 0 && right.x == 0);
  CHECK(SettingsOverlay_HandleKey(SDLK_ESCAPE, true, false));
  CHECK(OverlayTouch_Screen() == kOverlayTouchScreen_Section);
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "input_test_sticks"));
  CHECK(SDL_DetachVirtualJoystick(id));
  SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
  g_settings = saved;
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
}

typedef struct VoxelSettingSave {
  bool submitted_voxel;
  unsigned submissions, drains;
} VoxelSettingSave;

static bool CaptureVoxelSetting(void *context, const char *path, const char *text, size_t size) {
  CHECK(path && size);
  VoxelSettingSave *save = context;
  ++save->submissions;
  save->submitted_voxel = strstr(text, "diorama_mode = Voxel 3D\n") != NULL;
  return true;
}

static bool DrainVoxelSetting(void *context) {
  VoxelSettingSave *save = context;
  ++save->drains;
  return true;
}

static void TestSaveSlotRandomizerGate(SDL_Renderer *renderer, SDL_Surface *surface) {
  const SettingsOverlaySaveSlotHooks hooks = {
      .scan = FakeSlotsScan, .draft = FakeSlotDraft, .view = FakeSlotView, .start = FakeSlotStart};
  uint64_t frames[2][3][2] = {0};
  for (int debug = 0; debug < 2; ++debug)
    for (int variant = 0; variant < 3; ++variant) {
      SettingsOverlay_Close();
      Settings_Init();
      g_settings.show_debug_settings = debug;
      slot_fixture_seed = variant == 1 ? 123456789 : 678901;
      slot_fixture_randomized = variant != 2;
      SettingsOverlay_SetSaveSlotHooks(&hooks);
      SettingsOverlay_Open();
      if (!debug) CHECK(!SettingsOverlay_OpenSaveSlots(true));
      CHECK(SettingsOverlay_OpenSaveSlots(false));
      int tab = -1, count = 0;
      CHECK(SettingsOverlay_GetTabState(&tab, &count) && tab == 0 && count == (debug ? 3 : 2));
      CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
      CHECK(SettingsOverlay_GetTabState(&tab, NULL) && tab == count - 1);
      CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
      CHECK(SettingsOverlay_GetTabState(&tab, NULL) && tab == 0);
      CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
      CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false)); /* Saved randomized campaign. */
      CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
      for (int row = 0; row < 10; ++row)
        CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
      frames[debug][variant][0] = SlotFrameHash(renderer, surface);
      if (!variant)
        SlotReviewFrame(renderer, surface, debug ? "slots-debug-on" : "slots-debug-off");
      CHECK(SettingsOverlay_HandleKey(SDLK_F3, true, false));
      for (int row = 0; row < 10; ++row) {
        frames[debug][variant][1] ^= SlotFrameHash(renderer, surface);
        frames[debug][variant][1] *= UINT64_C(1099511628211);
        CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
      }
    }
  for (int view = 0; view < 2; ++view) {
    CHECK(frames[0][0][view] == frames[0][1][view]); /* Seed does not affect hidden UI. */
    CHECK(frames[0][0][view] == frames[0][2][view]); /* Neither does the on/off status. */
    CHECK(frames[1][0][view] != frames[1][1][view]); /* Debug UI still shows the stored seed. */
  }
  slot_fixture_seed = 678901;
  slot_fixture_randomized = true;
  SettingsOverlay_Close();
  Settings_Init();
  g_settings.show_debug_settings = true;
  SettingsOverlay_SetSaveSlotHooks(&hooks);
  SettingsOverlay_Open();
  CHECK(SettingsOverlay_OpenSaveSlots(true));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  RowToKey("slot_seed");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  g_settings.show_debug_settings = false;
  SettingsOverlay_Refresh();
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_regions"));
  RowToKey("slot_start");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!slot_started_draft.randomizer.enabled); /* A fresh draft cannot bypass the gate. */
  SettingsOverlay_Open();
  CHECK(SettingsOverlay_OpenSaveSlots(false));
  g_settings.show_debug_settings = true;
  SettingsOverlay_Refresh();
  NavToTab(2);
  CHECK(SettingsOverlay_HandleKey(SDLK_F3, true, false));
  g_settings.show_debug_settings = false;
  SettingsOverlay_Refresh();
  int tab = -1, count = 0;
  CHECK(SettingsOverlay_GetTabState(&tab, &count) && tab == 0 && count == 2);
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_regions")); /* Details were dismissed. */
  SettingsOverlay_Close();
  SettingsOverlay_SetSaveSlotHooks(NULL);
}

/* Exercise localized layout through the same input path as the release tour.
 * Native-renderer snapshots are optional; navigation assertions always run. */
static int s_hint_icons, s_hint_labels;
static char s_hint_label[192];

static bool MissingHintButton(ArRenderDevice *device, ArButtonGlyph glyph, ArRenderTexture *out) {
  (void)device;
  (void)out;
  ++s_hint_icons;
  CHECK(glyph.symbol == kArButtonGlyphSymbol_RightStick);
  return false;
}

static bool RecordHintLabel(ArRenderDevice *device, const struct ArLocalizationFrame *frame,
                            const ArUiTextRun *run, ArTextSurface *out) {
  (void)device;
  (void)frame;
  (void)out;
  if (!s_hint_labels++) CHECK(!strcmp(run->utf8, "Settings"));
  CHECK(run->tint.a > 0.55f && run->tint.a < 0.58f);
  snprintf(s_hint_label, sizeof(s_hint_label), "%s", run->utf8);
  return false;
}

static void TestTitleControllerHint(SDL_Surface *surface) {
  const Settings saved = g_settings;
  g_settings.settings_shortcut_used = false;
  g_settings.reduced_motion = true;
  g_settings.input_device = kInputDevice_Gamepad;
  uint32 *binding = &g_settings.input_bind[kInputClass_Gamepad][kInputAction_Menu];
  *binding = INPUT_BIND_MAKE(kInputBind_PadButton, SDL_GAMEPAD_BUTTON_RIGHT_STICK, false);
  ArButtonPrompt prompt;
  CHECK(InputMap_GamepadActionPrompt(kInputAction_Menu, &prompt));
  char expected[192];
  snprintf(expected, sizeof(expected), "%s  Settings", prompt.label);
  SettingsOverlayHintAssets assets = {.label = RecordHintLabel, .button = MissingHintButton};
  const ArRenderExtentI output = {surface->w, surface->h};
  SettingsOverlay_ArmTitleHint();
  g_settings.localization_button_prompts = 1;
  g_settings.localization_presentation = 0;
  SettingsOverlay_RenderTitleHint(true, output, &assets);
  CHECK(s_hint_icons == 1 && !s_hint_labels);

  /* Both text modes try the icon. A failed texture falls back to the binding. */
  g_settings.localization_presentation = 1;
  SettingsOverlay_RenderTitleHint(true, output, &assets);
  CHECK(s_hint_icons == 2 && s_hint_labels == 2 && !strcmp(s_hint_label, expected));
  g_settings.localization_button_prompts = 0;
  SettingsOverlay_RenderTitleHint(true, output, &assets);
  CHECK(s_hint_icons == 2 && s_hint_labels == 3 && !strcmp(s_hint_label, expected));

  g_settings.localization_button_prompts = 1;
  *binding = INPUT_BIND_MAKE(kInputBind_PadAxis, SDL_GAMEPAD_AXIS_LEFTX, true);
  CHECK(InputMap_GamepadActionPrompt(kInputAction_Menu, &prompt));
  snprintf(expected, sizeof(expected), "%s  Settings", prompt.label);
  SettingsOverlay_RenderTitleHint(true, output, &assets);
  CHECK(s_hint_icons == 2 && !strcmp(s_hint_label, expected));
  assets.touch_menu = true;
  SettingsOverlay_RenderTitleHint(true, output, &assets);
  CHECK(!strcmp(s_hint_label, "MENU  Settings"));
  assets.touch_menu = false;
  g_settings.input_device = kInputDevice_Keyboard;
  SettingsOverlay_RenderTitleHint(true, output, &assets);
  CHECK(s_hint_icons == 2 && !strcmp(s_hint_label, "Esc  Settings"));
  SettingsOverlay_RenderTitleHint(false, output, &assets);
  g_settings = saved;
}

static void TestSaveAdvancedShortcut(SDL_Renderer *renderer, SDL_Surface *surface) {
  SettingsOverlay_Close();
  Settings_Init();
  const SettingsOverlaySaveSlotHooks hooks = {.scan = FakeSlotsScan};
  SettingsOverlay_SetSaveSlotHooks(&hooks);
  SettingsOverlay_Open();
  CHECK(SettingsOverlay_OpenSaveSlots(false));
  (void)SlotFrameHash(renderer, surface);
  const MenuLayout layout = BuildLayout(surface->w, surface->h);
  const ArRenderRectI heading = LogicalRect(&layout, 20, 20, 110, kGlyphSize);
  SDL_Surface *slot_heading = SDL_CreateSurface(heading.w, heading.h, surface->format);
  SDL_Rect source = {heading.x, heading.y, heading.w, heading.h};
  CHECK(slot_heading && SDL_BlitSurface(surface, &source, slot_heading, NULL));
  int actions = s_action_calls, starts = slot_start_calls;
  /* No wrap/scroll to the footer required from the initially active slot. */
  CHECK(SettingsOverlay_HandleKey(SDLK_A, true, true));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_list"));
  CHECK(SettingsOverlay_HandleKey(SDLK_A, true, false));
  CHECK(strncmp(SettingsOverlay_SelectedKey(), "slot_", 5));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "save_backend"));
  /* Advanced keeps the slot manager's sidebar, not the top-level sections. */
  (void)SlotFrameHash(renderer, surface);
  SDL_Surface *advanced_heading = SDL_CreateSurface(heading.w, heading.h, surface->format);
  CHECK(advanced_heading && SDL_BlitSurface(surface, &source, advanced_heading, NULL));
  if (slot_heading && advanced_heading) {
    CHECK(slot_heading->pitch == advanced_heading->pitch);
    CHECK(!memcmp(slot_heading->pixels, advanced_heading->pixels,
                  slot_heading->pitch * slot_heading->h));
  }
  SDL_DestroySurface(slot_heading);
  SDL_DestroySurface(advanced_heading);
  SlotReviewFrame(renderer, surface, "slots-advanced-nested");
  g_settings.save_backend = kSaveBackend_Ini;
  CHECK(SettingsOverlay_HandleKey(SDLK_A, true,
                                  true)); /* held shortcut must not reset Advanced's row */
  CHECK(g_settings.save_backend == kSaveBackend_Ini);
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_list"));
  /* Browsing another save must not retarget the active-save tools, switch
   * slots, or lose the selected preview/page/detail focus on return. */
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_use"));
  SlotReviewFrame(renderer, surface, "slots-advanced-shortcut-hint");
  g_settings.input_bind[kInputClass_Keyboard][kInputAction_Y] =
      INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_V, false);
  char hint[64];
  CHECK(OverlayMenuInput_Hint(hint, sizeof(hint), kMenuNav_Reset, kInputClass_Keyboard) &&
        !strcmp(hint, "V"));
  CHECK(SettingsOverlay_HandleKey(SDLK_A, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_use"));
  CHECK(SettingsOverlay_HandleKey(SDLK_V, true, false));
  CHECK(strncmp(SettingsOverlay_SelectedKey(), "slot_", 5));
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_use"));
  int tab = -1;
  CHECK(SettingsOverlay_GetTabState(&tab, NULL) && tab == 1);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_confirm"));
  CHECK(SettingsOverlay_HandleKey(SDLK_V, true, false)); /* shortcut cannot escape a confirmation */
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_confirm"));
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_F3, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_V, true, false)); /* or a read-only Details dialog */
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_use"));
  CHECK(SettingsOverlay_HandleKey(SDLK_F3, true, false));
  CHECK(SDL_InitSubSystem(SDL_INIT_GAMEPAD));
  SDL_VirtualJoystickDesc pad;
  SDL_INIT_INTERFACE(&pad);
  pad.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  pad.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  pad.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1;
  pad.name = "Save shortcut test";
  const SDL_JoystickID id = SDL_AttachVirtualJoystick(&pad);
  CHECK(id != 0);
  SDL_Event event = {0};
  event.type = SDL_EVENT_GAMEPAD_ADDED;
  event.gdevice.which = id;
  InputMap_HandleEvent(&event);
  event.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
  event.gbutton.which = id;
  const uint32 binding = g_settings.input_bind[kInputClass_Gamepad][kInputAction_Y];
  CHECK(INPUT_BIND_KIND(binding) == kInputBind_PadButton);
  event.gbutton.button = INPUT_BIND_CODE(binding);
  CHECK(SettingsOverlay_HandleGamepadEvent(&event));
  CHECK(strncmp(SettingsOverlay_SelectedKey(), "slot_", 5));
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_use"));
  CHECK(s_action_calls == actions && slot_start_calls == starts);
  SettingsOverlay_Close();
  CHECK(SettingsOverlay_BeginSaveSetup());
  for (int i = 0; i < 4; ++i) {
    event.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
    event.gbutton.button = INPUT_BIND_CODE(g_settings.input_bind[kInputClass_Gamepad]
        [i < 2 ? kInputAction_Menu : kInputAction_Start]);
    CHECK(SettingsOverlay_HandleGamepadEvent(&event));
    event.type = SDL_EVENT_GAMEPAD_BUTTON_UP;
    CHECK(SettingsOverlay_HandleGamepadEvent(&event));
    CHECK(SettingsOverlay_IsOpen());
    CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_list") == (i % 2 == 1));
  }
  SettingsOverlay_CloseForLifecycle();
  CHECK(!OverlayTouch_SaveSetupRequired());
  if (renderer) TestTitleControllerHint(surface);
  event.type = SDL_EVENT_GAMEPAD_REMOVED;
  event.gdevice.which = id;
  InputMap_HandleEvent(&event);
  InputMap_Shutdown();
  SDL_DetachVirtualJoystick(id);
  SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
  SettingsOverlay_Close();
  SettingsOverlay_SetSaveSlotHooks(NULL);
  Settings_Init();
}
static void TestSaveAdvancedActions(SDL_Renderer *renderer, SDL_Surface *surface) {
  SettingsOverlay_Close();
  Settings_Init();
  g_settings.show_debug_settings = true;
  const SettingsOverlaySaveSlotHooks hooks = {.scan = FakeSlotsScan,
                                              .choose_file = FakeSlotChooseFile,
                                              .poll_file = FakeSlotPollFile,
                                              .cancel_file = FakeSlotCancelFile,
                                              .file_action = FakeSlotFileAction,
                                              .apply_edits = FakeSlotApplyEdits};
  SettingsOverlay_SetSaveSlotHooks(&hooks);
  SettingsOverlay_Open();
  NavToSection(kSection_Save);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false)); /* Preview LUNA. */
  for (unsigned i = 0; i < 3; ++i)
    CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_advanced"));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  RowToKey("save_backend");
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "save_autobackup"));
  RowToKey("save_import");
  SlotReviewFrame(renderer, surface, "advanced-active-target");
  int calls = s_action_calls;
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_confirm"));
  SlotReviewFrame(renderer, surface, "advanced-import-confirm");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(s_action_calls == calls); /* Default cancel. */
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(s_action_calls == calls);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  ++slot_active_fingerprint;
  CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(s_action_calls == calls); /* Changed target. */
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(s_action_calls == ++calls && s_action_desc == Settings_Find("save_import"));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false)); /* Fake host stays open after import. */
  const char *edits[] = {"save_apply_session", "save_apply_persist"};
  for (unsigned i = 0; i < 2; ++i) {
    RowToKey(edits[i]);
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_confirm"));
    CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
    CHECK(s_action_calls == calls);
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    ++slot_active_fingerprint;
    CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    CHECK(s_action_calls == calls); /* Changed slots must not receive the edit. */
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    CHECK(s_action_calls == ++calls && s_action_desc == Settings_Find(edits[i]));
    CHECK(!g_settings.save_edit_armed);
  }
  slot_edit_success = false;
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(s_action_calls == ++calls && !strcmp(SettingsOverlay_SelectedKey(), "slot_confirm"));
  SlotReviewFrame(renderer, surface, "advanced-edit-failure");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "save_apply_persist"));
  slot_edit_success = true;
  RowToKey("save_import");
  slot_file_choice = kSaveFileDialog_Pending;
  int choices = slot_file_choices;
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(slot_file_choices == choices + 1 && s_action_calls == calls);
  slot_file_choice = kSaveFileDialog_Cancelled;
  SettingsOverlay_Refresh();
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "save_import") && s_action_calls == calls);
  slot_file_choice = kSaveFileDialog_Pending;
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  ++slot_active_fingerprint; /* Target changed while the native picker was open. */
  slot_file_choice = kSaveFileDialog_Selected;
  SettingsOverlay_Refresh();
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "save_import") && s_action_calls == calls);
  slot_file_choice = kSaveFileDialog_Failed;
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_confirm"));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(s_action_calls == calls && !strcmp(SettingsOverlay_SelectedKey(), "save_import"));
  slot_file_choice = kSaveFileDialog_Selected;
  const char *exports[] = {"save_export_campaign", "save_export_srm", "save_export_ini"};
  for (unsigned i = 0; i < 3; ++i) {
    RowToKey(exports[i]);
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    CHECK(s_action_calls == ++calls && s_action_desc == Settings_Find(exports[i]));
    CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_confirm")); /* Destination receipt. */
    SlotReviewFrame(renderer, surface, "advanced-export-result");
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    CHECK(!strcmp(SettingsOverlay_SelectedKey(), exports[i]));
  }
  slot_file_success = false;
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(s_action_calls == ++calls && !strcmp(SettingsOverlay_SelectedKey(), "slot_confirm"));
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "save_export_ini"));
  slot_file_success = true;
  slot_file_choice = kSaveFileDialog_Pending;
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  int cancels = slot_file_cancels;
  CHECK(SettingsOverlay_OpenSaveSlots(false)); /* A programmatic return also abandons the picker. */
  CHECK(slot_file_cancels == ++cancels && !strcmp(SettingsOverlay_SelectedKey(), "slot_advanced"));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  RowToKey("save_import");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  SettingsOverlay_Close();
  CHECK(slot_file_cancels == cancels + 1 && s_action_calls == calls);
  slot_file_choice = kSaveFileDialog_Selected;
  /* Save failure must keep the editor open; only a successful, confirmed
   * Apply and restart closes the overlay for the host's prepared restart. */
  SettingsOverlay_Open();
  CHECK(SettingsOverlay_OpenSaveSlots(false));
  CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_advanced"));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  RowToKey("save_apply_restart");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  SlotReviewFrame(renderer, surface, "advanced-restart-confirm");
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(s_action_calls == calls && SettingsOverlay_IsOpen());
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  ++slot_active_fingerprint;
  CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(s_action_calls == calls && SettingsOverlay_IsOpen());
  slot_edit_success = false;
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(s_action_calls == ++calls && SettingsOverlay_IsOpen());
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_confirm"));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "save_apply_restart"));
  slot_edit_success = true;
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(s_action_calls == ++calls && !SettingsOverlay_IsOpen());
  CHECK(s_action_desc == Settings_Find("save_apply_restart"));
  SettingsOverlay_SetSaveSlotHooks(NULL);
  slot_active_fingerprint = 111;
}
static void TestSaveSlotLocales(SDL_Renderer *renderer, SDL_Surface *surface) {
  for (unsigned locale = 0; locale < kArUiLocale_Count; ++locale) {
    SettingsOverlay_Close();
    Settings_Init();
    g_settings.show_debug_settings = true;
    g_settings.interface_language = locale;
    const SettingsOverlaySaveSlotHooks hooks = {.scan = FakeSlotsScan,
                                                .draft = FakeSlotDraft,
                                                .view = FakeSlotView,
                                                .choose_file = FakeSlotChooseFile,
                                                .poll_file = FakeSlotPollFile,
                                                .cancel_file = FakeSlotCancelFile,
                                                .file_action = FakeSlotFileAction};
    SettingsOverlay_SetSaveSlotHooks(&hooks);
    SettingsOverlay_Open();
    NavToSection(kSection_Save);
    char name[96];
#define SLOT_LOCALE_FRAME(label)                                                                   \
  do {                                                                                             \
    snprintf(name, sizeof(name), "%s-%s", ArUiCatalog_LocaleTag(locale), label);                   \
    SlotReviewFrame(renderer, surface, name);                                                      \
  } while (0)
    SLOT_LOCALE_FRAME("navigation");
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_list"));
    CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
    CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
    SLOT_LOCALE_FRAME("summary");
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
    SLOT_LOCALE_FRAME("regions");
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
    SLOT_LOCALE_FRAME("randomizer");
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    SLOT_LOCALE_FRAME("switch-action");
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_confirm"));
    SLOT_LOCALE_FRAME("switch-confirm");
    CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
    CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
    CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_type"));
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false)); /* Randomized setup. */
    RowToKey("slot_regions");
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    SLOT_LOCALE_FRAME("setup-regions");
    CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
    CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_regions"));
    RowToKey("slot_start");
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    SLOT_LOCALE_FRAME("setup-confirm");
    CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
    CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
    CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
    CHECK(SettingsOverlay_HandleKey(SDLK_UP, true, false));
    CHECK(!strcmp(SettingsOverlay_SelectedKey(), "slot_advanced"));
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    RowToKey("save_import");
    SLOT_LOCALE_FRAME("advanced-target");
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    SLOT_LOCALE_FRAME("advanced-confirm");
#undef SLOT_LOCALE_FRAME
    SettingsOverlay_Close();
  }
  Settings_Init();
  SettingsOverlay_SetSaveSlotHooks(NULL);
}

#include "save_slots_release_capture.inc"
#include "touch_controls_test.inc"
#include "settings_overlay_touch_test.inc"

#ifdef AR_OVERLAY_UI_FONT
static void CheckEnhancedComparisonLabels(SDL_Renderer *renderer, SDL_Surface *surface) {
  const char *labels[] = {"AUTHENTIC", "ENHANCED", "COMPARE"};
  const ArRenderRectI bounds[] = {
      {17, 29, surface->w * 3 / 4, 24},
      {19, 77, 96, 32}, /* Fit a narrow output without switching font routes. */
  };
  const size_t bytes = (size_t)surface->pitch * surface->h;
  void *native = malloc(bytes);
  CHECK(native != NULL);
  for (size_t b = 0; b < sizeof(bounds) / sizeof(bounds[0]); ++b)
    for (size_t l = 0; l < sizeof(labels) / sizeof(labels[0]); ++l) {
      const ArRenderRectI box = bounds[b];
      CHECK(SDL_SetRenderDrawColor(renderer, 32, 24, 16, 255));
      CHECK(SDL_RenderClear(renderer));
      const int scale = box.h / kSettingsOverlayGlyphSize;
      const int width = SettingsOverlay_GameTextWidth(labels[l], scale);
      SettingsOverlay_DrawGameText(box.x + (box.w - width) / 2, box.y,
                                    scale, 255, labels[l]);
      CHECK(SDL_RenderPresent(renderer));
      if (native) memcpy(native, surface->pixels, bytes);
      CHECK(SDL_RenderClear(renderer));
      CHECK(SettingsOverlay_DrawEnhancedLabel(box, 255, labels[l]));
      CHECK(SDL_RenderPresent(renderer));
      if (native) CHECK(memcmp(native, surface->pixels, bytes) != 0);
      int x0 = surface->w, x1 = -1, y0 = surface->h, y1 = -1;
      for (int y = 0; y < surface->h; ++y) {
        const uint32_t *pixels =
            (const uint32_t *)((const uint8_t *)surface->pixels + y * surface->pitch);
        for (int x = 0; x < surface->w; ++x) {
          if (pixels[x] == UINT32_C(0xff201810)) continue;
          CHECK(x >= box.x && x < box.x + box.w && y >= box.y && y < box.y + box.h);
          if (x < x0) x0 = x;
          if (x > x1) x1 = x;
          if (y < y0) y0 = y;
          if (y > y1) y1 = y;
        }
      }
      CHECK(x1 > x0 && y1 > y0);
      CHECK(abs(x0 + x1 + 1 - (2 * box.x + box.w)) <= 2);
      CHECK(abs(y0 + y1 + 1 - (2 * box.y + box.h)) <= 2);
    }
  free(native);
}
#endif

int main(int argc, char **argv) {
  if (argc == 2 && !strcmp(argv[1], "--dump-layer-help")) {
    s_dump_catalog = true;
    CheckLayerHelpCatalog();
    return 0;
  }
  char settings_path[160];
  char settings_temporary[164];
  snprintf(settings_path, sizeof(settings_path), "/tmp/actraiser-overlay-settings-%ld.ini",
           (long)getpid());
  snprintf(settings_temporary, sizeof(settings_temporary), "%s.tmp", settings_path);
  Test_SetEnv("AR_OVERLAY_TEST_SETTINGS_PATH", settings_path, 1);
  remove(settings_path);
  remove(settings_temporary);
  Test_SetEnv("SDL_VIDEODRIVER", "dummy", 1);
  Test_SetEnv("SDL_AUDIODRIVER", "dummy", 1);

  DisplayGeometry_SetHorizontal(43, 43);
  Settings_ClearConfigLayer();
  Settings_Init();
  CheckMenuDeviceGateTruthTable();
  Settings_SetActionObserver(ActionObserved);
  /* Most of this test drives every tab and row, including the developer-only
   * ones (the town Light/Weather dials, the inspector). Turn debug settings on
   * so they are all present; a dedicated block below toggles it back off and
   * checks that they collapse. */
  g_settings.show_debug_settings = true;
  SettingsOverlay_Refresh();

  int surface_width = 640;
  int surface_height = 480;
  const char *preview_size = getenv("AR_OVERLAY_TEST_SIZE");
  if (preview_size) (void)sscanf(preview_size, "%dx%d", &surface_width, &surface_height);
  if (surface_width <= 0) surface_width = 640;
  if (surface_height <= 0) surface_height = 480;

  CHECK(SDL_Init(SDL_INIT_VIDEO));
  CheckMenuInputHints();
  SDL_Surface *surface = SDL_CreateSurface(surface_width, surface_height, SDL_PIXELFORMAT_ARGB8888);
  CHECK(surface != NULL);
  SDL_Renderer *renderer = surface ? SDL_CreateSoftwareRenderer(surface) : NULL;
  CHECK(renderer != NULL);
  ArRenderDevice render_device = {0};
  ArSdlRenderBackend render_backend = {0};
  CHECK(ArSdlRenderBackend_Bind(&render_device, &render_backend, renderer));
  size_t rom_size = 0;
  uint8_t *rom_data = ReadOptionalRom(&rom_size);
  CHECK(SettingsOverlay_Init(&render_device, NULL, rom_data, rom_size));
  const uint64_t region_badges = CheckRegionBadges(&render_device, renderer, surface, false);
  SettingsOverlay_SetManualHooks(&kFakeManualHooks);
  TestSessionWindowModeMenu(settings_path);
  g_settings.show_debug_settings = true;
  SettingsOverlay_Refresh();
  /* Device-reset recovery: rebuild every atlas in place. All rendering below
   * runs against the REBUILT textures, so a broken reload shows up in the
   * preview captures too. */
  CHECK(SettingsOverlay_ReloadTextures(rom_data, rom_size));
  CHECK(CheckRegionBadges(&render_device, renderer, surface, true) == region_badges);
  SettingsOverlay_SetInspectorInfoProvider(InspectorInfo);
  free(rom_data);
  CheckPerformanceOverlay(&render_device, renderer, surface);

  /* Output-space text is shared by the manual and the FPS counter. Keep a
   * real software-renderer regression around the batched glyph path so a bad
   * index/UV layout cannot turn the performance overlay into an invisible
   * one while the ordinary per-glyph menu continues to pass. */
  if (renderer && surface) {
    CHECK(SDL_SetRenderLogicalPresentation(renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED));
    CHECK(SDL_SetRenderViewport(renderer, NULL));
    CHECK(SDL_SetRenderClipRect(renderer, NULL));
    SDL_SetRenderDrawColor(renderer, 32, 24, 16, 255);
    CHECK(SDL_RenderClear(renderer));
    SettingsOverlay_DrawGameText(8, 8, 2, 255, "FPS 123.4");
    CHECK(SDL_RenderPresent(renderer));
    int changed_pixels = 0;
    const int text_width = SettingsOverlay_GameTextWidth("FPS 123.4", 2);
    for (int y = 8; y < 8 + 2 * kSettingsOverlayGlyphSize; y++)
      for (int x = 8; x < 8 + text_width; x++) {
        Uint8 r = 0, g = 0, b = 0, a = 0;
        CHECK(SDL_ReadSurfacePixel(surface, x, y, &r, &g, &b, &a));
        if (r != 32 || g != 24 || b != 16) changed_pixels++;
      }
    CHECK(changed_pixels > 0);

    /* Package names arrive as UTF-8 from whoever authored the pack. The
     * overlay's atlas is ASCII-only, but its measuring must still count
     * characters: a name is as many cells as a reader would count, so right
     * alignment lands correctly and truncation cannot cut a character in
     * half. Byte counting made "Francais" with a cedilla nine cells wide. */
    const int ascii = SettingsOverlay_GameTextWidth("Francais", 2);
    CHECK(SettingsOverlay_GameTextWidth("Fran\u00e7ais", 2) == ascii);
    /* Decomposed and precomposed spellings occupy the same cells. */
    CHECK(SettingsOverlay_GameTextWidth("Franc\u0327ais", 2) == ascii);
    /* Scripts with no glyphs still measure one cell per character. */
    CHECK(SettingsOverlay_GameTextWidth("\u65e5\u672c\u8a9e", 2) ==
          SettingsOverlay_GameTextWidth("abc", 2));
    /* Malformed input must not run past the terminator or hang. */
    /* A bad byte costs one cell and never swallows the rest of the name. */
    const char malformed[] = {'a', (char)0xff, (char)0xfe, 'b', 0};
    CHECK(SettingsOverlay_GameTextWidth(malformed, 2) == SettingsOverlay_GameTextWidth("abcd", 2));
    CHECK(SettingsOverlay_GameTextWidth("", 2) == 0);
    SettingsOverlay_DrawGameText(8, 40, 2, 255, "Fran\u00e7ais \u65e5\u672c");
#ifdef AR_OVERLAY_UI_FONT
    ArTextBackend ui_backend;
    ArSdlTextBackend_Init(&ui_backend);
    const ArFontResourceId ui_fallbacks[] = {
        ArHostFontResources_RegisterFile(&s_font_store, AR_OVERLAY_UI_JP_FONT, NULL, 0),
        ArHostFontResources_RegisterFile(&s_font_store, AR_OVERLAY_UI_AR_FONT, NULL, 0),
        ArHostFontResources_RegisterFile(&s_font_store, AR_OVERLAY_UI_HE_FONT, NULL, 0)};
    const ArTextBackendConfig ui_fonts = {
        .struct_size = sizeof(ui_fonts),
        .abi_version = AR_TEXT_BACKEND_CONFIG_ABI_VERSION,
        .font_stack_id = "test-interface",
        .resources = ArHostFontResources_Provider(&s_font_store),
        .primary_font =
            ArHostFontResources_RegisterFile(&s_font_store, AR_OVERLAY_UI_FONT, NULL, 0),
        .fallback_fonts = ui_fallbacks,
        .fallback_font_count = sizeof(ui_fallbacks) / sizeof(ui_fallbacks[0]),
        .font_revision = 2,
        .cached_size_capacity = 16};
    char ui_error[kArTextRasterErrorCapacity] = {0};
    bool ui_ready =
        SettingsOverlay_SetTextBackend(&ui_backend, &ui_fonts, ui_error, sizeof(ui_error));
    if (!ui_ready) fprintf(stderr, "interface font: %s\n", ui_error);
    CHECK(ui_ready);
    CheckEnhancedComparisonLabels(renderer, surface);
    /* Metadata must be readable before any game pack is activated. Exercise
     * the same trusted host stack, with no selected-pack font resources. */
    ArTextBackendInstance metadata_font = {0};
    CHECK(ArTextBackendInstance_Create(&metadata_font, &ui_backend, &ui_fonts, ui_error,
                                       sizeof(ui_error)));
    const ArTextRasterizer *metadata_rasterizer = ArTextBackendInstance_Get(&metadata_font);
    const char *metadata_names[] = {"العَرَبِيَّة (AR 123)", "עִבְרִית (HE 123)", "فارسی",
                                    "اردو ٹ ڈ ڑ ں ھ ے"};
    for (size_t name = 0; name < sizeof(metadata_names) / sizeof(metadata_names[0]); ++name) {
      const char *text = metadata_names[name];
      for (size_t i = 0, bytes = strlen(text); i < bytes;) {
        uint32_t scalar = 0;
        if (!ArUnicode_DecodeScalar(text, bytes, i, &scalar, &i)) {
          CHECK(false);
          break;
        }
        bool present = false;
        CHECK(ArTextRasterizer_HasGlyph(metadata_rasterizer, scalar, &present, ui_error,
                                        sizeof(ui_error)) &&
              present);
      }
      SDL_SetRenderDrawColor(renderer, 32, 24, 16, 255);
      CHECK(SDL_RenderClear(renderer));
      SettingsOverlay_DrawGameText(9, 41, 3, 255, text);
      CHECK(SDL_RenderPresent(renderer));
      size_t ink = 0;
      const int width = SettingsOverlay_GameTextWidth(text, 3);
      CHECK(width > 0);
      for (int y = 0; y < surface->h; ++y) {
        const uint32_t *pixels =
            (const uint32_t *)((const uint8_t *)surface->pixels + y * surface->pitch);
        for (int x = 0; x < surface->w; ++x) {
          if (pixels[x] == UINT32_C(0xff201810)) continue;
          ++ink;
          CHECK(x >= 9 && x < 9 + width && y >= 41 && y < 65);
        }
      }
      CHECK(ink > 30);
    }
    ArTextBackendInstance_Destroy(&metadata_font);
    /* The real host font must draw more than the old replacement marks. Use
     * non-tile-aligned output coordinates to catch accidental integer division
     * when bridging the overlay's logical and output-pixel drawing APIs. */
    SDL_SetRenderDrawColor(renderer, 32, 24, 16, 255);
    CHECK(SDL_RenderClear(renderer));
    SettingsOverlay_DrawGameText(9, 41, 3, 255, "Fran?ais ???");
    CHECK(SDL_RenderPresent(renderer));
    size_t reference_size = (size_t)surface->pitch * (size_t)surface->h;
    void *reference = malloc(reference_size);
    CHECK(reference != NULL);
    if (reference) memcpy(reference, surface->pixels, reference_size);
    CHECK(SDL_RenderClear(renderer));
    SettingsOverlay_DrawGameText(9, 41, 3, 255, "Français 日本語");
    CHECK(SDL_RenderPresent(renderer));
    if (reference) CHECK(memcmp(reference, surface->pixels, reference_size) != 0);
    const int unicode_width = SettingsOverlay_GameTextWidth("Français 日本語", 3);
    CHECK(unicode_width > 0 && unicode_width < SettingsOverlay_GameTextWidth("Fran?ais ???", 3));
    CHECK(SettingsOverlay_GameTextWidth("Français", 3) ==
          SettingsOverlay_GameTextWidth("Franc\u0327ais", 3));
    for (int y = 0; y < surface->h; ++y) {
      const uint32_t *pixels =
          (const uint32_t *)((const uint8_t *)surface->pixels + y * surface->pitch);
      for (int x = 0; x < surface->w; ++x)
        if (x < 9 || x >= 9 + unicode_width || y < 41 || y >= 65)
          CHECK(pixels[x] == UINT32_C(0xff201810));
    }
    const char *unicode_preview = getenv("AR_OVERLAY_UNICODE_TEST_BMP");
    if (unicode_preview && unicode_preview[0]) CHECK(SDL_SaveBMP(surface, unicode_preview));
    if (reference) memcpy(reference, surface->pixels, reference_size);
    size_t reset_rom_size = 0;
    uint8_t *reset_rom = ReadOptionalRom(&reset_rom_size);
    CHECK(SettingsOverlay_ReloadTextures(reset_rom, reset_rom_size));
    free(reset_rom);
    CHECK(SDL_RenderClear(renderer));
    SettingsOverlay_DrawGameText(9, 41, 3, 255, "Français 日本語");
    CHECK(SDL_RenderPresent(renderer));
    if (reference) CHECK(memcmp(reference, surface->pixels, reference_size) == 0);
    free(reference);
#endif

    /* PiP reuses the same native frame atlas at output coordinates. Exercise
     * the checked draw seam with exact scaled-tile dimensions; it must render
     * both with a real ROM atlas and with the normal host-frame fallback used
     * by this test when AR_OVERLAY_TEST_ROM is absent. */
    const ArRenderRectI comparison_frame = {80, 56, 176, 144};
    SDL_SetRenderDrawColor(renderer, 32, 24, 16, 255);
    CHECK(SDL_RenderClear(renderer));
    CHECK(SettingsOverlay_DrawGameFrame(comparison_frame, 2));
    CHECK(SDL_RenderPresent(renderer));
    changed_pixels = 0;
    for (int y = comparison_frame.y; y < comparison_frame.y + comparison_frame.h; y++)
      for (int x = comparison_frame.x; x < comparison_frame.x + comparison_frame.w; x++) {
        Uint8 r = 0, g = 0, b = 0, a = 0;
        CHECK(SDL_ReadSurfacePixel(surface, x, y, &r, &g, &b, &a));
        if (r != 32 || g != 24 || b != 16) changed_pixels++;
      }
    CHECK(changed_pixels > 0);
    const char *frame_preview = getenv("AR_OVERLAY_GAME_FRAME_TEST_BMP");
    if (frame_preview && frame_preview[0]) CHECK(SDL_SaveBMP(surface, frame_preview));
  }

  /* Headless SDL reports no refresh rate; let a preview inject one so the
   * "Vsync NHz" row can be eyeballed. */
  const char *refresh_hz = getenv("AR_OVERLAY_TEST_REFRESH_HZ");
  if (refresh_hz && refresh_hz[0]) {
    HostDisplayStatus_SetNominalRefreshHz(atoi(refresh_hz));
    HostDisplayStatus_SetVsyncActive(true);
  }

  SettingsOverlay_Open();
  CHECK(SettingsOverlay_IsOpen());
  CheckManualSectionAvailability();
  CheckInterfaceCatalogs(renderer, surface);
  CheckDecisions(renderer, surface);
  if (renderer) {
    /* Fullscreen 4:3 leaves SDL's game presentation pillarboxed on a wide
     * output. The overlay is terminal host UI: it discards that coordinate
     * space and game-local clip, draws into the bars, and deliberately leaves
     * full-output coordinates active for the host UI that follows it. */
    CHECK(
        SDL_SetRenderLogicalPresentation(renderer, 1024, 768, SDL_LOGICAL_PRESENTATION_LETTERBOX));
    SDL_Rect game_clip = {0, 0, 1024, 768};
    CHECK(SDL_SetRenderClipRect(renderer, &game_clip));
    SDL_SetRenderDrawColor(renderer, 32, 24, 16, 255);
    SDL_RenderClear(renderer);
    SettingsOverlay_Render((ArRenderRectI){0, 0, surface_width, surface_height});
    int logical_width = -1, logical_height = -1;
    SDL_RendererLogicalPresentation logical_mode = SDL_LOGICAL_PRESENTATION_LETTERBOX;
    CHECK(
        SDL_GetRenderLogicalPresentation(renderer, &logical_width, &logical_height, &logical_mode));
    CHECK(logical_width == 0 && logical_height == 0);
    CHECK(logical_mode == SDL_LOGICAL_PRESENTATION_DISABLED);
    CHECK(!SDL_RenderViewportSet(renderer));
    SDL_Rect overlay_viewport = {-1, -1, -1, -1};
    CHECK(SDL_GetRenderViewport(renderer, &overlay_viewport));
    const SDL_Rect full_output = {0, 0, surface_width, surface_height};
    CHECK(SDL_RectsEqual(&overlay_viewport, &full_output));
    CHECK(!SDL_RenderClipEnabled(renderer));
    SDL_RenderPresent(renderer);
    /* On a wide target, surviving pixels in the left pillar prove this was a
     * real full-output draw rather than state bookkeeping alone. */
    const int content_width = surface_height * 4 / 3;
    const int pillar_width = (surface_width - content_width) / 2;
    if (pillar_width > 0 && surface) {
      int changed = 0;
      for (int y = 0; y < surface_height && changed == 0; y++) {
        for (int x = 0; x < pillar_width; x++) {
          Uint8 r = 0, g = 0, b = 0, a = 0;
          CHECK(SDL_ReadSurfacePixel(surface, x, y, &r, &g, &b, &a));
          if (r != 32 || g != 24 || b != 16) {
            changed++;
            break;
          }
        }
      }
      CHECK(changed > 0);
    }
    const char *preview = getenv("AR_OVERLAY_TEST_BMP");
    if (preview && preview[0]) CHECK(SDL_SaveBMP(surface, preview));
    /* Scroll to the Refresh rate row and capture it to eyeball the Hz label. */
    const char *rpreview = getenv("AR_OVERLAY_TEST_REFRESH_BMP");
    if (rpreview && rpreview[0]) {
      NavToSection(kSection_Video);
      NavToTab(0);
      CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
      RowToKey("refresh_mode");
      SDL_SetRenderDrawColor(renderer, 32, 24, 16, 255);
      SDL_RenderClear(renderer);
      SettingsOverlay_Render((ArRenderRectI){0, 0, surface_width, surface_height});
      SDL_RenderPresent(renderer);
      CHECK(SDL_SaveBMP(surface, rpreview));
      CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
    }
  }

  /* Tab cycling follows the player's OWN SNES L/R keyboard bindings, not
   * hardcoded keys. With the defaults (L=Q, R=W) both directions must work
   * from the nav column — the R half of this regressed once because the
   * overlay guessed Q/E instead of consulting the bindings. */
  NavToSection(kSection_Video);
  {
    int start = -1, count = -1;
    CHECK(SettingsOverlay_GetTabState(&start, &count));
    CHECK(count >= 2);
    CHECK(SettingsOverlay_HandleKey(SDLK_W, true, false)); /* SNES R */
    int after_r = -1;
    CHECK(SettingsOverlay_GetTabState(&after_r, NULL));
    CHECK(after_r == (start + 1) % count);
    CHECK(SettingsOverlay_HandleKey(SDLK_Q, true, false)); /* SNES L */
    int after_l = -1;
    CHECK(SettingsOverlay_GetTabState(&after_l, NULL));
    CHECK(after_l == start);
  }

  /* The overlay opens on primary navigation. B enters the selected section;
   * only then do Up/Down select rows and Left/Right edit values. */
  NavToTab(0);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "graphics_preset"));
  OverlayTouchRow preset_row, filter_row;
  CHECK(OverlayTouch_RowAt(0, &preset_row) && preset_row.desc == Settings_Find("graphics_preset") && preset_row.available);
  long choices[kGraphicsPreset_Count];
  CHECK(OverlayTouch_EnumValues(preset_row.desc, choices, kGraphicsPreset_Count) == kGraphicsPreset_Count);
  CHECK(choices[kGraphicsPreset_Custom] == kGraphicsPreset_Custom);
  CHECK(strstr(preset_row.help, "Original 2D") != NULL);
  OverlayTouch_SetValue(preset_row.desc, kGraphicsPreset_Classic);
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.graphics_preset == kGraphicsPreset_Enhanced);
  CHECK(OverlayTouch_RowAt(0, &preset_row) && !strcmp(preset_row.value, "Enhanced"));
  CHECK(strstr(preset_row.help, "particles") != NULL);
  RowToKey("hd_mode7");
  int filter_index = 0;
  while (filter_index < OverlayTouch_RowCount() &&
         OverlayTouch_RowAt(filter_index, &filter_row) && !filter_row.focused) ++filter_index;
  CHECK(filter_index < OverlayTouch_RowCount() && filter_row.preset_match && filter_row.available);
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  CHECK(OverlayTouch_RowAt(filter_index, &filter_row) && !filter_row.preset_match);
  CHECK(OverlayTouch_RowAt(0, &preset_row) && !strcmp(preset_row.value, "Enhanced*"));
  CHECK(strstr(filter_row.help, "Enhanced default is On.") != NULL);
  CHECK(strstr(preset_row.help, "Select again") != NULL);
  CHECK(!strcmp(OverlayTouch_TabLabel(0), "General*"));
  CHECK(!strcmp(OverlayTouch_TabLabel(1), "CRT"));
  RowToKey("graphics_preset");
  HostClockStub_SetMilliseconds(HostClock_Milliseconds() + 3000);
  SettingsOverlay_Tick();
  const char *preset_preview = getenv("AR_OVERLAY_TEST_PRESET_BMP");
  if (renderer && preset_preview && preset_preview[0]) {
    SDL_SetRenderDrawColor(renderer, 32, 24, 16, 255);
    SDL_RenderClear(renderer);
    SettingsOverlay_Render((ArRenderRectI){0, 0, surface_width, surface_height});
    SDL_RenderPresent(renderer);
    CHECK(SDL_SaveBMP(surface, preset_preview));
  }
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(g_settings.hd_mode7 && !Settings_GraphicsPresetModified());
  CHECK(!strcmp(OverlayTouch_TabLabel(0), "General"));
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  CHECK(g_settings.graphics_preset == kGraphicsPreset_Classic);
  /* Reapplying Enhanced saved Enhanced* to Custom. Browsing Classic did
   * not replace it, and the strength preference stays outside the slot. */
  RowToKey("reduced_motion");
  CHECK(!g_settings.reduced_motion);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(g_settings.reduced_motion && !Settings_GraphicsPresetModified());
  RowToKey("graphics_preset");
  OverlayTouch_SetValue(preset_row.desc, kGraphicsPreset_Custom);
  CHECK(g_settings.graphics_preset == kGraphicsPreset_Custom);
  CHECK(!g_settings.hd_mode7 && g_settings.action_effect_lighting);
  CHECK(OverlayTouch_RowAt(0, &preset_row) && !strcmp(preset_row.value, "Custom"));
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.graphics_preset == kGraphicsPreset_Classic && g_settings.reduced_motion);
  RowToKey("reduced_motion");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!g_settings.reduced_motion);
  RowToKey("hud_scale_percent");
  const SettingDesc *hud_scale = Settings_Find("hud_scale_percent");
  CHECK(hud_scale != NULL);
  if (hud_scale) {
    CHECK(hud_scale->maxval == 400);
    CHECK(Settings_SetLong(hud_scale, hud_scale->maxval) >= kSettingChange_Unchanged);
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
    CHECK(g_settings.hud_scale_percent == 0);
    HostClockStub_SetMilliseconds(HostClock_Milliseconds() + 5000);
    SettingsOverlay_Tick();
    CHECK(g_settings.hud_scale_percent == 0); /* held Right stops at wrap */
    char formatted[32];
    CHECK(Settings_FormatValue(hud_scale, formatted, sizeof(formatted)) > 0);
    CHECK(!strcmp(formatted, "Match game"));
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, false, false));
  }
  RowToKey("menu_scale_percent");
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "menu_scale_percent"));
  /* menu_scale is an Int row: the press applies the step live, and releasing
   * the key flushes the deferred settings.ini write (numeric rows no longer
   * open a text editor). */
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  int auto_x = surface_width * 100 / 464;
  int auto_y = surface_height * 100 / 208;
  int auto_scale = auto_x < auto_y ? auto_x : auto_y;
  auto_scale = auto_scale / 25 * 25;
  if (auto_scale < 25) auto_scale = 25;
  if (auto_scale > 800) auto_scale = 800;
  int expected_scale = auto_scale < 800 ? auto_scale + 25 : 800;
  CHECK(g_settings.menu_scale_percent == expected_scale);
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, false, false)); /* release flushes */
  FILE *saved = fopen(settings_path, "rb");
  CHECK(saved != NULL);
  if (saved) fclose(saved);

  /* Classic filters can be selected independently without a replacement pack. */
  CHECK(!g_settings.hd_mode7 && !g_settings.hd_town_filter);
  OverlayTouch_SetValue(Settings_Find("hd_mode7"), 1);
  RowToKey("hd_mode7");
  CHECK(g_settings.hd_mode7 && !g_settings.hd_town_filter);
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  CHECK(!g_settings.hd_mode7 && !g_settings.hd_town_filter);
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.hd_mode7 && !g_settings.hd_town_filter);
  RowToKey("hd_town_filter");
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.hd_mode7 && g_settings.hd_town_filter);
  CHECK(!g_settings.sim3d_mode && !g_settings.sim3d_world_navigation);

  /* Aspect rows share the Video section's General tab. */
  RowToKey("extended_aspect");
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.extended_aspect == kScreenAspect_169);
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.extended_aspect == kScreenAspect_1610);

  /* Keyboard and touch must agree, including while toggling debug live. */
  RowToKey("display_mode");
  const SettingDesc *profile = Settings_Find("display_mode");
  long profiles[kDisplayMode_PresetCount];
  CHECK(OverlayTouch_EnumValues(profile, profiles, kDisplayMode_PresetCount) == 3);
  CHECK(profiles[1] == kDisplayMode_WideRaw);
  CHECK(strstr(SettingsOverlay_LocalizedHelp(kArUiLocale_English, profile), "Widescreen raw"));
  OverlayTouch_SetValue(profile, kDisplayMode_43);
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.display_mode == kDisplayMode_WideRaw);
  OverlayTouch_SetValue(Settings_Find("show_debug_settings"), 0);
  CHECK(OverlayTouch_EnumValues(profile, profiles, kDisplayMode_PresetCount) == 2);
  CHECK(profiles[0] == kDisplayMode_43 && profiles[1] == kDisplayMode_WideFull);
  CHECK(!strstr(SettingsOverlay_LocalizedHelp(kArUiLocale_English, profile), "Widescreen raw"));
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.display_mode == kDisplayMode_WideFull);
  OverlayTouch_SetValue(profile, kDisplayMode_WideRaw);
  CHECK(g_settings.display_mode == kDisplayMode_WideFull);
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  CHECK(g_settings.display_mode == kDisplayMode_43);
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.display_mode == kDisplayMode_WideFull);
  OverlayTouch_SetValue(Settings_Find("show_debug_settings"), 1);

  /* Widescreen is now a TAB of Video rather than its own nav entry, and
   * switching tabs must swap the row list without leaving the section.
   * Video has General, CRT and the debug-only Widescreen tab. */
  CHECK(OverlayTouch_TabCount() == 3);
  NavToTab(2);
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "ws_action"));
  NavToTab(0);
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "graphics_preset"));
  CHECK(OverlayTouch_RowAt(0, &preset_row) && !strcmp(preset_row.value, "Classic*"));
  static const char *const general_first_rows[] = {
    "graphics_preset", "window_mode", "render_resolution", "extended_aspect",
    "scene_antialiasing", "scene_supersampling", "refresh_mode",
  };
  for (size_t i = 0; i < sizeof(general_first_rows) / sizeof(general_first_rows[0]); ++i) {
    CHECK(OverlayTouch_RowAt((int)i, &filter_row) &&
          filter_row.desc == Settings_Find(general_first_rows[i]));
    CHECK(filter_row.divider_before == (i == 1));
  }
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));

  /* Drive the Town 3D section through the same key path a user does. This
   * guards both the master toggle and the A/B stage selectors against
   * becoming display-only rows. */
  NavToSection(kSection_Town3D);
  CHECK(!strcmp(OverlayTouch_SectionTitle(), "Towns"));
  NavToTab(0);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "graphics_preset"));
  CHECK(OverlayTouch_RowAt(0, &preset_row) && !strcmp(preset_row.value, "Classic*"));
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "sim3d_mode"));
  CHECK(!g_settings.sim3d_mode);
  CHECK(!g_settings.sim3d_world_navigation);
  CHECK(g_settings.sim3d_world_navigation_lighting);
  CHECK(g_settings.sim3d_world_navigation_clouds);
  CHECK(g_settings.sim3d_world_navigation_cloud_shadows);
  CHECK(g_settings.sim3d_world_navigation_atmosphere);
  CHECK(g_settings.sim3d_world_navigation_towns);
  CHECK(g_settings.sim3d_world_navigation_relief);
  CHECK(g_settings.sim3d_world_navigation_ground_detail);
  CHECK(g_settings.sim3d_world_navigation_mountains);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(g_settings.sim3d_mode);
  RowToKey("sim3d_church");
  CHECK(!g_settings.sim3d_church);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(g_settings.sim3d_church && Sim3D_ChurchIsOn());
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!g_settings.sim3d_church);
  RowToKey("sim3d_voxel_preset");
  long presets[kSimBackgroundVoxelPreset_Count];
  CHECK(!Settings_IsMenuVisible(Settings_Find("sim3d_voxel_detail")));
  const int preset_count = OverlayTouch_EnumValues(Settings_Find("sim3d_voxel_preset"),
      presets, kSimBackgroundVoxelPreset_Count);
  CHECK(preset_count == kSimBackgroundVoxelPreset_Count - 1);
  for (int i = 0; i < preset_count; ++i) CHECK(presets[i] != kSimBackgroundVoxelPreset_Billboards);
  CHECK(g_settings.sim3d_voxel_preset == kSimBackgroundVoxelPreset_Balanced);
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  CHECK(g_settings.sim3d_voxel_preset == kSimBackgroundVoxelPreset_Performance);
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  CHECK(g_settings.sim3d_voxel_preset == kSimBackgroundVoxelPreset_Off);
  for (int i = 0; i < 2; ++i) CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.sim3d_voxel_preset == kSimBackgroundVoxelPreset_Balanced);
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.sim3d_voxel_preset == kSimBackgroundVoxelPreset_Custom);
  CHECK(Settings_IsMenuVisible(Settings_Find("sim3d_voxel_detail")));
#if AR_SIM3D_TERRAIN_ELEVATION
  RowToKey("sim3d_landscape_height_pct");
  CHECK(g_settings.sim3d_landscape_height_pct == kSimTownTerrainLandscapeHeightDefaultPct);
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  CHECK(g_settings.sim3d_landscape_height_pct ==
        kSimTownTerrainLandscapeHeightDefaultPct - kSimTownTerrainLandscapeHeightStepPct);
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.sim3d_landscape_height_pct == kSimTownTerrainLandscapeHeightDefaultPct);
#endif
  RowToKey("sim3d_voxel_detail");
  CHECK(g_settings.sim3d_voxel_detail == kSimBackgroundVoxelDetail_High);
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.sim3d_voxel_detail == kSimBackgroundVoxelDetail_Ultra);
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  CHECK(g_settings.sim3d_voxel_detail == kSimBackgroundVoxelDetail_High);
  RowToKey("sim3d_voxel_lod");
  CHECK(g_settings.sim3d_voxel_lod == kSimBackgroundVoxelLod_Adaptive);
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  CHECK(g_settings.sim3d_voxel_lod == kSimBackgroundVoxelLod_Fixed);
  RowToKey("sim3d_voxel_shading");
  CHECK(g_settings.sim3d_voxel_shading == kSimBackgroundVoxelShading_MaterialAware);
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  CHECK(g_settings.sim3d_voxel_shading == kSimBackgroundVoxelShading_AmbientOcclusion);
  RowToKey("sim3d_voxel_style");
  CHECK(g_settings.sim3d_voxel_style == kSimBackgroundVoxelStyle_Varied);
  RowToKey("sim3d_voxel_facing");
  CHECK(g_settings.sim3d_voxel_facing == kSimBackgroundVoxelFacing_PerModel);
  RowToKey("sim3d_voxel_render_scale");
  CHECK(g_settings.sim3d_voxel_render_scale == kSimBackgroundVoxelRenderScale_PixelClean);
  /* Walk to a stage toggle by key rather than counting rows: the stage list
   * grows every time a render stage lands. Toggling one from the menu must
   * also change what the renderer is asked for, since the fold is the only
   * thing standing between these rows and the frame payload. */
  NavToTab(1);
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "sim3d_world_navigation"));
  CHECK(!strcmp(OverlayTouch_TabLabel(1), "World"));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(OverlayTouch_TabLabel(1), "World*"));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(OverlayTouch_TabLabel(1), "World"));
  NavToTab(2);
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "sim3d_shadows"));
  CHECK(g_settings.sim3d_shadows);
  CHECK(Settings_Sim3DRequestedFeatures() & kSimFeature_Shadows);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!g_settings.sim3d_shadows);
  CHECK(!strcmp(OverlayTouch_TabLabel(2), "Effects*"));
  CHECK(!(Settings_Sim3DRequestedFeatures() & kSimFeature_Shadows));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(g_settings.sim3d_shadows);
  /* The camera/light/weather splits are separate tabs of the same section. */
  NavToTab(3);
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "sim3d_camera_mode"));
  NavToTab(4);
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "sim3d_shadow_opacity_pct"));
  NavToTab(5);
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "sim3d_underlay_haze_pct"));

  /* Every tab ends with one section-scoped reset button. Town 3D spans four
   * registry categories, including hidden developer dials, and the button
   * must restore all four without touching Audio (or any other section).
   * The first confirm only arms it; the second performs and persists it. */
  const SettingDesc *sim_tilt = Settings_Find("sim3d_tilt_x_mrad");
  const SettingDesc *sim_shadow = Settings_Find("sim3d_shadow_opacity_pct");
  const SettingDesc *sim_corner = Settings_Find("sim3d_cull_corner_px");
  const SettingDesc *volume = Settings_Find("audio_master_volume");
  CHECK(Settings_SetLong(sim_tilt, sim_tilt->defval - sim_tilt->step) == kSettingChange_Applied);
  CHECK(Settings_SetLong(sim_shadow, sim_shadow->defval - sim_shadow->step) ==
        kSettingChange_Applied);
  CHECK(Settings_SetLong(sim_corner, sim_corner->defval + sim_corner->step) ==
        kSettingChange_Applied);
  CHECK(Settings_SetLong(volume, 75) == kSettingChange_Applied);
  CHECK(Settings_SetLong(Settings_Find("sim3d_world_navigation"), 1) == kSettingChange_Applied);
  CHECK(Settings_SetLong(Settings_Find("sim3d_shadows"), 0) == kSettingChange_Applied);
  CHECK(g_settings.sim3d_mode); /* made non-default by the Scene test above */
  RowToKey("reset_section_defaults");
  const char *reset_preview = getenv("AR_OVERLAY_RESET_TEST_BMP");
  if (renderer && reset_preview && reset_preview[0]) {
    SDL_SetRenderDrawColor(renderer, 32, 24, 16, 255);
    SDL_RenderClear(renderer);
    SettingsOverlay_Render((ArRenderRectI){0, 0, surface_width, surface_height});
    SDL_RenderPresent(renderer);
    CHECK(SDL_SaveBMP(surface, reset_preview));
  }
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false)); /* arm */
  CHECK(g_settings.sim3d_mode);
  CHECK(g_settings.sim3d_tilt_x_mrad != sim_tilt->defval);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false)); /* confirm */
  CHECK(!g_settings.sim3d_mode);
  CHECK(!g_settings.sim3d_world_navigation && g_settings.sim3d_shadows);
  CHECK(!strcmp(OverlayTouch_TabLabel(1), "World"));
  CHECK(!strcmp(OverlayTouch_TabLabel(2), "Effects"));
  CHECK(g_settings.sim3d_tilt_x_mrad == sim_tilt->defval);
  CHECK(g_settings.sim3d_shadow_opacity_pct == sim_shadow->defval);
  CHECK(g_settings.sim3d_cull_corner_px == sim_corner->defval);
  CHECK(g_settings.audio_master_volume == 75);
  CHECK(Settings_Reset(volume) == kSettingChange_Applied);
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));

  TestCompletionToggle(settings_path);

  /* Audio frequency is a bounded preset selector, not an arbitrary integer
   * editor. Volume and music controls precede device tuning. The
   * default is Auto (device-native, Hz==0 sentinel); stepping LEFT pins the
   * explicit 48 kHz preset. */
  NavToSection(kSection_Audio);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(OverlayTouch_RowAt(1, &filter_row) && filter_row.desc == Settings_Find("audio_master_volume"));
  CHECK(OverlayTouch_RowAt(2, &filter_row) && filter_row.desc == Settings_Find("audio_music_volume"));
  CHECK(OverlayTouch_RowAt(3, &filter_row) && filter_row.desc == Settings_Find("audio_sfx_volume"));
  CHECK(OverlayTouch_RowAt(7, &filter_row) && filter_row.divider_before &&
        filter_row.desc == Settings_Find("audio_frequency"));
  RowToKey("audio_frequency");
  CHECK(g_settings.audio_frequency == kAudioFrequency_Auto);
  CHECK(Settings_AudioFrequencyHz() == 0);
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  CHECK(g_settings.audio_frequency == kAudioFrequency_48000);
  CHECK(Settings_AudioFrequencyHz() == 48000);
  /* The last step down mutes music only. Release saves the change. */
  RowToKey("audio_music_volume");
  const SettingDesc *music_volume = Settings_Find("audio_music_volume");
  CHECK(Settings_SetLong(music_volume, 5) == kSettingChange_Applied);
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  CHECK(g_settings.audio_music_volume == 0);
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, false, false));
  CHECK(Settings_Reset(music_volume) == kSettingChange_Applied);
  CHECK(Settings_Load(settings_path));
  CHECK(g_settings.audio_music_volume == 0);
  CHECK(g_settings.audio_master_volume == 100 && g_settings.audio_sfx_volume == 100);
  for (int locale = 0; locale < kArUiLocale_Count; ++locale) {
    char value[32];
    SettingsOverlay_LocalizedValue((ArUiLocale)locale, music_volume, value, sizeof(value));
    CHECK(!strcmp(value, "0%"));
    const char *help = SettingsOverlay_LocalizedHelp((ArUiLocale)locale, music_volume);
    CHECK(strstr(help, "0%") || strstr(help, "0 %"));
  }
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, false, false));
  CHECK(g_settings.audio_music_volume == 5 && g_settings.audio_sfx_volume == 100);
  CHECK(Settings_Reset(music_volume) == kSettingChange_Applied);
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));

  /* Graphics API appears only once the platform offers a choice, and stepping
   * skips backends this build cannot create (Metal on a Windows-like host) in
   * both directions. The value names what Automatic is running on. */
  {
    const SettingDesc *api = Settings_Find("gpu_backend");
    Settings_SetGpuBackendsOffered((1u << kGpuBackend_Direct3D12) | (1u << kGpuBackend_Vulkan));
    NavToSection(kSection_Video);
    NavToTab(0);
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    CHECK(OverlayTouch_RowAt(1, &filter_row) && filter_row.desc == api && filter_row.divider_before);
    CHECK(OverlayTouch_RowAt(2, &filter_row) && filter_row.desc == Settings_Find("window_mode") &&
          !filter_row.divider_before);
    CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
    CHECK(!strcmp(SettingsOverlay_SelectedKey(), "gpu_backend"));
    CHECK(g_settings.gpu_backend == kGpuBackend_Automatic);
    CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
    CHECK(g_settings.gpu_backend == kGpuBackend_Vulkan);
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
    CHECK(g_settings.gpu_backend == kGpuBackend_Automatic);
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
    CHECK(g_settings.gpu_backend == kGpuBackend_Direct3D12);
    CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
    CHECK(g_settings.gpu_backend == kGpuBackend_Automatic);
    char value[128];
    SettingsOverlay_LocalizedValue(kArUiLocale_English, api, value, sizeof(value));
    CHECK(!strcmp(value, "Automatic"));
    Settings_SetGpuBackendActive(kGpuBackend_Direct3D12);
    SettingsOverlay_Refresh();
    CHECK(OverlayTouch_RowAt(7, &filter_row) && filter_row.desc == Settings_Find("refresh_mode"));
    CHECK(OverlayTouch_RowAt(8, &filter_row) && filter_row.desc == Settings_Find("gpu_frames_in_flight"));
    SettingsOverlay_LocalizedValue(kArUiLocale_English, api, value, sizeof(value));
    CHECK(!strcmp(value, "Automatic (Direct3D 12)"));
    for (int locale = 0; locale < kArUiLocale_Count; ++locale) {
      SettingsOverlay_LocalizedValue((ArUiLocale)locale, api, value, sizeof(value));
      CHECK(strstr(value, "Direct3D 12") != NULL);
    }
    CHECK(Settings_SetText(api, "Direct3D 12") == kSettingChange_RestartPending);
    SettingsOverlay_LocalizedValue(kArUiLocale_English, api, value, sizeof(value));
    CHECK(!strcmp(value, "Direct3D 12"));
    CHECK(Settings_Reset(api) == kSettingChange_RestartPending);
    Settings_SetGpuBackendActive(kGpuBackend_Automatic);
    Settings_SetGpuBackendsOffered(0);
    CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  }

  /* Hold-to-accelerate lives on Camera sensitivity: a wide 10..400 Int with a
   * base step of 1, so the ramp is actually visible (unlike a 0..100 row whose
   * coarse step would equal its base). A tap steps by one and — proven by the
   * value moving at all — never opens a text editor (BeginEditing would leave
   * the value untouched). Holding then releasing flushes one deferred save. */
  NavToSection(kSection_Controls);
  NavToTab(0);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  const SettingDesc *sens = Settings_Find("input_cam_sensitivity");
  CHECK(sens && sens->type == kSettingType_Int && sens->step == 1);
  int sens_default = g_settings.input_cam_sensitivity;
  CHECK(Settings_SetLong(sens, 150) >= kSettingChange_Applied); /* != default */
  RowToKey("input_cam_sensitivity");
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));  /* tap down */
  CHECK(g_settings.input_cam_sensitivity == 149);            /* stepped, not text-edited */
  CHECK(!SettingsOverlay_IsEditing());                       /* numeric never opens a field */
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, false, false)); /* release */
  /* Confirm (B) on a numeric row is a single fine step up, still no editor. */
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(g_settings.input_cam_sensitivity == 150);
  CHECK(!SettingsOverlay_IsEditing());

  /* The pure ramp: a fresh hold moves one base step, a long hold moves more. */
  CHECK(SettingsOverlay_HoldStepForTest(sens, 0) == 1);
  CHECK(SettingsOverlay_HoldStepForTest(sens, 4000) > 1);

  /* Drive the tick with an injected clock so acceleration is deterministic:
   * press up, let the initial delay pass, then repeats well past the ramp knee
   * move the value by far more than a tap — and it clamps to the range. */
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false)); /* press up */
  int after_press = g_settings.input_cam_sensitivity;
  CHECK(after_press == 151); /* one base step up from 150 */
  uint64_t base = HostClock_Milliseconds();
  for (int i = 1; i <= 40; i++) {
    HostClockStub_SetMilliseconds(base + (uint64_t)i * 60);
    SettingsOverlay_Tick();
  }
  CHECK(g_settings.input_cam_sensitivity > after_press + 5);  /* accelerated */
  CHECK(g_settings.input_cam_sensitivity <= 400);             /* normalized to range */
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, false, false)); /* release */
  CHECK(Settings_SetLong(sens, sens_default) >= kSettingChange_Applied);
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));

  /* The genuine string holdouts still open a text field: pins are arbitrary
   * PAR codes. Confirm B enters editing, and Escape leaves it without a value
   * change — this is the one path numeric rows deliberately no longer use. */
  NavToSection(kSection_Cheats);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  RowToKey("pins");
  CHECK(Settings_Find("pins")->type == kSettingType_Custom);
  CHECK(!SettingsOverlay_IsEditing());
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false)); /* B opens the field */
  CHECK(SettingsOverlay_IsEditing());
  CHECK(SettingsOverlay_HandleKey(SDLK_ESCAPE, true, false));
  CHECK(!SettingsOverlay_IsEditing());
  CHECK(SettingsOverlay_IsOpen());
  /* Exercise the actual input wiring, not just the standalone Unicode helper.
   * Delete four user-perceived characters, then commit an ordinary valid pin.
   * Byte-wise deletion leaves debris and prevents that final value parsing. */
  const SettingDesc *pins = Settings_Find("pins");
  CHECK(Settings_SetText(pins, "") != kSettingChange_Rejected);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(SettingsOverlay_IsEditing());
  CHECK(SettingsOverlay_HandleText("e\u0301日本👩🏽‍💻"));
  for (int i = 0; i < 4; ++i)
    CHECK(SettingsOverlay_HandleKey(SDLK_BACKSPACE, true, false));
  CHECK(SettingsOverlay_HandleText("bad\xff")); /* Rejected atomically. */
  CHECK(SettingsOverlay_HandleText("7E00210A"));
  CHECK(SettingsOverlay_HandleKey(SDLK_RETURN, true, false));
  CHECK(!SettingsOverlay_IsEditing());
  CHECK(g_settings.pin_count == 1 && g_settings.pins[0].off == 0x21 &&
        g_settings.pins[0].val == 0x0a);
  CHECK(Settings_Reset(pins) >= kSettingChange_Applied);
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));

  /* Controls: the Devices tab holds device/analog rows, and the Keyboard and
   * Gamepad tabs are the two binding pages — the tab now drives
   * input_bind_page, which no longer lists itself as a row. */
  CheckStickTester(renderer, surface);
  NavToSection(kSection_Controls);
  NavToTab(0);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "input_device"));
  CHECK(!Settings_IsMenuVisible(Settings_Find("input_bind_page")));
  RowToKey("input_rumble");
  CHECK(g_settings.input_rumble);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false) && !g_settings.input_rumble);
  const int strength_row = InputMap_GamepadCount() ? 3 : 2;
  CHECK(OverlayTouch_RowAt(strength_row, &filter_row) &&
        filter_row.desc == Settings_Find("input_rumble_strength") &&
        !filter_row.available && strstr(filter_row.help, "Enable Controller rumble"));
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false) && g_settings.input_rumble);
  CHECK(OverlayTouch_RowAt(strength_row, &filter_row) &&
        filter_row.available && !strcmp(filter_row.value, "70%"));
  OverlayTouch_SetValue(filter_row.desc, 45);
  CHECK(g_settings.input_rumble_strength == 45);
  OverlayTouch_SetValue(filter_row.desc, 70);
  NavToTab(1);
  CHECK(g_settings.input_bind_page == kInputClass_Keyboard);
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "bind_key_up"));
  CHECK(OverlayTouch_RowAt(12, &filter_row) && filter_row.desc == Settings_Find("bind_key_shoot_up"));
  CHECK(OverlayTouch_RowAt(17, &filter_row) && filter_row.divider_before &&
        filter_row.desc == Settings_Find("bind_key_cam_yaw_left"));

  const char *controls_preview = getenv("AR_OVERLAY_CONTROLS_TEST_BMP");
  if (renderer && controls_preview && controls_preview[0]) {
    SDL_SetRenderDrawColor(renderer, 32, 24, 16, 255);
    SDL_RenderClear(renderer);
    SettingsOverlay_Render((ArRenderRectI){0, 0, surface_width, surface_height});
    SDL_RenderPresent(renderer);
    CHECK(SDL_SaveBMP(surface, controls_preview));
  }

  /* Drive one full rebind the way a player would: select the row, arm
   * capture, and feed the raw SDL event — the capture path takes scancodes,
   * not keycodes, so it bypasses SettingsOverlay_HandleKey entirely. */
  CHECK(!SettingsOverlay_IsCapturing());
  CHECK(SettingsOverlay_HandleKey(SDLK_RETURN, true, false));
  CHECK(SettingsOverlay_IsCapturing());
  /* A gamepad event must not land in a keyboard row. */
  SDL_Event pad = {0};
  pad.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
  pad.gbutton.button = SDL_GAMEPAD_BUTTON_NORTH;
  CHECK(SettingsOverlay_HandleCaptureEvent(&pad));
  CHECK(SettingsOverlay_IsCapturing());

  SDL_Event key = {0};
  key.type = SDL_EVENT_KEY_DOWN;
  key.key.scancode = SDL_SCANCODE_I;
  CHECK(SettingsOverlay_HandleCaptureEvent(&key));
  CHECK(!SettingsOverlay_IsCapturing());
  CHECK(g_settings.input_bind[kInputClass_Keyboard][kInputAction_Up] ==
        INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_I, false));

  /* Escape aborts an armed row and leaves the old binding intact. */
  CHECK(SettingsOverlay_HandleKey(SDLK_RETURN, true, false));
  CHECK(SettingsOverlay_IsCapturing());
  key.key.scancode = SDL_SCANCODE_ESCAPE;
  CHECK(SettingsOverlay_HandleCaptureEvent(&key));
  CHECK(!SettingsOverlay_IsCapturing());
  CHECK(g_settings.input_bind[kInputClass_Keyboard][kInputAction_Up] ==
        INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_I, false));
  /* Y restores the row default. */
  CHECK(SettingsOverlay_HandleKey(SDLK_A, true, false));
  CHECK(g_settings.input_bind[kInputClass_Keyboard][kInputAction_Up] ==
        INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_UP, false));

  /* Stepping to the Gamepad tab swaps the listed rows to the gamepad set and
   * writes the page setting through, so a reopened menu agrees with it. */
  NavToTab(2);
  CHECK(g_settings.input_bind_page == kInputClass_Gamepad);
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "bind_pad_up"));
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(SettingsOverlay_IsCapturing());
  CHECK(SettingsOverlay_HandleCaptureEvent(&pad));
  CHECK(!SettingsOverlay_IsCapturing());
  CHECK(g_settings.input_bind[kInputClass_Gamepad][kInputAction_Up] ==
        INPUT_BIND_MAKE(kInputBind_PadButton, SDL_GAMEPAD_BUTTON_NORTH, false));
  CheckTouchControls();
  NavToTab(1);
  CHECK(g_settings.input_bind_page == kInputClass_Keyboard);
  /* Read-only diagnostics must not re-synchronize a page selector behind the
   * caller's back. The explicit refresh restores the active tab's page. */
  g_settings.input_bind_page = kInputClass_Gamepad;
  const Settings before_queries = g_settings;
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "bind_key_up"));
  CHECK(SettingsOverlay_GetTabState(NULL, NULL));
  CHECK(SettingsOverlay_GetNavigationState(NULL, NULL, NULL, NULL));
  CHECK(memcmp(&before_queries, &g_settings, sizeof(g_settings)) == 0);
  SettingsOverlay_Refresh();
  CHECK(g_settings.input_bind_page == kInputClass_Keyboard);
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));

  /* The Save section's tabs are the Actions page plus five editor pages. The
   * backend/arming controls and apply/export commands now live only on the
   * Actions tab instead of repeating on every page. */
  NavToSection(kSection_Save);
  NavToTab(kSaveEditorPage_Actions);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "save_slots"));
  RowToKey("save_backend");
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "save_backend"));
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.save_backend == 1);
  CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.save_edit_armed);
  CHECK(Settings_SetText(Settings_Find("save_prog_fillmore"), "act2-cleared") ==
        kSettingChange_Applied);
  const char *save_preview = getenv("AR_OVERLAY_SAVE_TEST_BMP");
  if (renderer && save_preview && save_preview[0]) {
    SDL_SetRenderDrawColor(renderer, 32, 24, 16, 255);
    SDL_RenderClear(renderer);
    SettingsOverlay_Render((ArRenderRectI){0, 0, surface_width, surface_height});
    SDL_RenderPresent(renderer);
    CHECK(SDL_SaveBMP(surface, save_preview));
  }

  /* Selecting a page tab writes the page setting through, and the row list
   * follows it. */
  NavToTab(kSaveEditorPage_Items);
  CHECK(g_settings.save_editor_page == kSaveEditorPage_Items);
  RowToKey("save_item_slot_1");
  NavToTab(kSaveEditorPage_Progress);
  CHECK(g_settings.save_editor_page == kSaveEditorPage_Progress);
  /* The export commands live on the Actions tab now; verify the observer path
   * still dispatches the final conversion action from there. */
  NavToTab(kSaveEditorPage_Actions);
  RowToKey("save_export_ini");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(s_action_calls == 1);
  CHECK(s_action_desc == Settings_Find("save_export_ini"));
  s_action_calls = 0;
  s_action_desc = NULL;
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));

  /* System > Tools carries the debug-settings switch and the host commands
   * (pause, restart, exit); Restart and Exit are the last two rows of this
   * tab, no longer permanent nav-column slots. */
  NavToSection(kSection_System);
  NavToTab(0);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "show_debug_settings"));
  RowToKey("toggle_pause");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(s_action_calls == 1);
  CHECK(s_action_desc == Settings_Find("toggle_pause"));
  RowToKey("restart_game");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(s_action_calls == 2);
  CHECK(s_action_desc == Settings_Find("restart_game"));
  RowToKey("exit_desktop");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(s_action_calls == 3);
  CHECK(s_action_desc == Settings_Find("exit_desktop"));

  /* System > Game groups original bug fixes ahead of QoL changes. Heading rows
   * are visible but never take the cursor. */
  NavToTab(1);
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "fix_aitos_event_queue"));
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.fix_aitos_event_queue);
  RowToKey("native_menu_quick_use");
  CHECK(!g_settings.native_menu_quick_use);
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.native_menu_quick_use);
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  CHECK(!g_settings.native_menu_quick_use);
  RowToKey("fix_bridge_limit");
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.fix_bridge_limit);
  RowToKey("remember_last_town");
  CHECK(g_settings.remember_last_town);
  CHECK(SettingsOverlay_HandleKey(SDLK_LEFT, true, false));
  CHECK(!g_settings.remember_last_town);
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.remember_last_town);

  RowToKey("death_heim_roster");
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.death_heim_roster == 1);

  /* Inspector is the section's third tab: its first row makes the enabled
   * state explicit, its second dispatches the complete scene-asset dump, and
   * the remainder is supplied by the read-only live-info provider. */
  NavToTab(2);
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "scene_inspector"));
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
  CHECK(g_settings.scene_inspector);
  if (renderer) {
    int calls_before = s_inspector_info_calls;
    SettingsOverlay_Render((ArRenderRectI){0, 0, surface_width, surface_height});
    CHECK(s_inspector_info_calls == calls_before + 1);
  }
  RowToKey("dump_scene_assets");
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(s_action_calls == 4);
  CHECK(s_action_desc == Settings_Find("dump_scene_assets"));
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));

  /* Debug-settings gate: with the switch on (set at startup) the town dials,
   * their A/B toggles, and the inspector are all visible. */
  const SettingDesc *debug_row = Settings_Find("show_debug_settings");
  CHECK(debug_row && !Settings_IsDebugOnly(debug_row)); /* never hides itself */
  CHECK(Settings_IsMenuVisible(Settings_Find("sim3d_tilt_x_mrad")));
  CHECK(Settings_IsMenuVisible(Settings_Find("sim3d_diagnostic_layers")));
  CHECK(Settings_IsMenuVisible(Settings_Find("scene_inspector")));
  CHECK(Settings_IsMenuVisible(Settings_Find("take_snapshot")));
  NavToSection(kSection_Town3D);
  {
    int tabs = -1;
    CHECK(SettingsOverlay_GetTabState(NULL, &tabs));
    CHECK(tabs == 6); /* Scene, World, Effects, Camera, Light, Weather */
  }

  /* Turn it off through the menu the way a player would (System > Tools). */
  NavToSection(kSection_System);
  NavToTab(0);
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  RowToKey("show_debug_settings");
  CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false)); /* on -> off */
  CHECK(!g_settings.show_debug_settings);

  /* The dials, internal A/B toggles, and inspector collapse out... */
  CHECK(!Settings_IsMenuVisible(Settings_Find("sim3d_tilt_x_mrad")));
  CHECK(!Settings_IsMenuVisible(Settings_Find("sim3d_diagnostic_layers")));
  CHECK(!Settings_IsMenuVisible(Settings_Find("sim3d_separated_composite")));
  CHECK(!Settings_IsMenuVisible(Settings_Find("diorama_layer_bg1")));
  CHECK(!Settings_IsMenuVisible(Settings_Find("take_snapshot")));
  CHECK(!Settings_IsMenuVisible(Settings_Find("scene_inspector")));
  /* ...while master toggles, major on/off effects, and camera mode stay. */
  CHECK(Settings_IsMenuVisible(Settings_Find("sim3d_mode")));
  CHECK(Settings_IsMenuVisible(Settings_Find("sim3d_world_navigation")));
  CHECK(Settings_IsMenuVisible(Settings_Find("sim3d_world_navigation_lighting")));
  CHECK(Settings_IsMenuVisible(Settings_Find("sim3d_world_navigation_clouds")));
  CHECK(Settings_IsMenuVisible(Settings_Find("sim3d_world_navigation_cloud_shadows")));
  CHECK(Settings_IsMenuVisible(Settings_Find("sim3d_world_navigation_atmosphere")));
  CHECK(Settings_IsMenuVisible(Settings_Find("sim3d_world_navigation_towns")));
  CHECK(Settings_IsMenuVisible(Settings_Find("sim3d_world_navigation_relief")));
  CHECK(Settings_IsMenuVisible(Settings_Find("sim3d_world_navigation_ground_detail")));
  CHECK(Settings_IsMenuVisible(Settings_Find("sim3d_world_navigation_mountains")));
  CHECK(Settings_IsMenuVisible(Settings_Find("sim3d_shadows")));
  CHECK(Settings_IsMenuVisible(Settings_Find("sim3d_camera_mode")));
#if AR_SIM3D_TERRAIN_ELEVATION
  CHECK(Settings_IsMenuVisible(Settings_Find("sim3d_landscape_height_pct")));
#else
  CHECK(!Settings_IsMenuVisible(Settings_Find("sim3d_landscape_height_pct")));
#endif
  CHECK(Settings_IsMenuVisible(Settings_Find("diorama_skybox")));
  CHECK(Settings_IsMenuVisible(Settings_Find("death_heim_roster")));
  CHECK(!Settings_IsMenuVisible(Settings_Find("death_heim_shuffle_order")));
  CHECK(!Settings_IsMenuVisible(Settings_Find("death_heim_seed")));
  /* System drops the all-debug Inspector tab, retaining Tools and Game. */
  {
    int tabs = -1;
    CHECK(SettingsOverlay_GetTabState(NULL, &tabs));
    CHECK(tabs == 2);
  }
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false)); /* back to nav column */
  /* Town 3D collapses to Scene, World, Effects and Camera; cycling never lands on a hidden tab. */
  NavToSection(kSection_Town3D);
  {
    int tabs = -1, active = -1;
    CHECK(SettingsOverlay_GetTabState(&active, &tabs));
    CHECK(tabs == 4);
    for (int i = 0; i < 6; i++) {
      CHECK(SettingsOverlay_HandleKey(SDLK_RIGHTBRACKET, true, false));
      CHECK(SettingsOverlay_GetTabState(&active, NULL));
      CHECK(active >= 0 && active < 4);
    }
  }
  /* Restore for the section-sweep contact sheet below. */
  g_settings.show_debug_settings = true;
  SettingsOverlay_Refresh();

  /* Every section stays reachable and its nav row stays inside the scroll
   * window, whatever the panel can fit. With AR_OVERLAY_PREVIEW_DIR set this
   * doubles as a contact sheet: one BMP per (section, tab), which is the only
   * practical way to eyeball a layout change across the whole menu. */
  const char *preview_dir = getenv("AR_OVERLAY_PREVIEW_DIR");
  /* Give the contact sheet a POPULATED layer editor. Without the hooks installed
   * every level tab renders its "enter a stage here" notice, which is the one
   * state that needs no review -- the layout worth eyeballing is a room with
   * planes, one of them expanded into its parameters. Fillmore act 2 with the
   * shipped rake on its water is the case the whole feature exists for. */
  if (preview_dir && preview_dir[0]) {
    SettingsOverlay_SetLayerEditorHooks(FakeLayerTable, FakeLayerRoom, FakeLayerSave);
    DioramaLayerOrder_ClearTable(&s_fake_layer_table);
    s_fake_room_live = true;
    DioramaRoomOverride *preview_room =
        DioramaLayerOrder_FindOrAdd(&s_fake_layer_table, s_fake_group, s_fake_map);
    if (preview_room) {
      DioramaLayerEditor_SetStrategy(&preview_room->planes[kDioramaPlane_Bg2Hi],
                                     kDioramaDepth_Stack);
      DioramaLayerEditor_SetStrategy(&preview_room->planes[SR_PPU_OVERLAY_BG1], kDioramaDepth_Rake);
    }
  }
  for (int section = 0; section < kDebugSectionCount; section++) {
    NavToSection(section);
    if (!renderer) continue;
    SettingsOverlay_Render((ArRenderRectI){0, 0, surface_width, surface_height});
    int selected = -1, top = -1, visible = -1, total = -1;
    CHECK(SettingsOverlay_GetNavigationState(&selected, &top, &visible, &total));
    CHECK(selected == section);
    CHECK(total == kDebugSectionCount);
    CHECK(selected >= top && selected < top + visible);
    if (!preview_dir || !preview_dir[0]) continue;

    int tabs = 0;
    CHECK(SettingsOverlay_GetTabState(NULL, &tabs));
    CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
    for (int tab = 0; tab < tabs; tab++) {
      NavToTab(tab);
      /* Park the cursor on the authored water plane so its parameter block is
       * expanded in the shot -- the expansion is the layout decision most worth
       * reviewing, and it is only visible on the selected plane. */
      if (section == kSection_Layers && strcmp(SettingsOverlay_SelectedKey(), "") != 0) {
        for (int guard = 0; guard < 32; guard++) {
          if (!strcmp(SettingsOverlay_SelectedKey(), "bg2hi")) break;
          CHECK(SettingsOverlay_HandleKey(SDLK_DOWN, true, false));
        }
        /* B expands rather than edits, so the shot shows the parameters without
         * changing the shape the room was seeded with. */
        CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
      }
      char path[256];
      snprintf(path, sizeof(path), "%s/section%d-tab%d.bmp", preview_dir, section, tab);
      SDL_SetRenderDrawColor(renderer, 32, 24, 16, 255);
      SDL_RenderClear(renderer);
      SettingsOverlay_Render((ArRenderRectI){0, 0, surface_width, surface_height});
      SDL_RenderPresent(renderer);
      CHECK(SDL_SaveBMP(surface, path));
    }
    CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  }

  /* Second contact sheet with debug settings OFF, so a layout review can see
   * the collapsed menu players actually get (Town 3D without Light/Weather,
   * System without Inspector, the dial rows gone). */
  if (renderer && preview_dir && preview_dir[0]) {
    g_settings.show_debug_settings = false;
    SettingsOverlay_Refresh();
    for (int section = 0; section < kPlayerSectionCount; section++) {
      NavToSection(section);
      int tabs = 0;
      CHECK(SettingsOverlay_GetTabState(NULL, &tabs));
      CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
      for (int tab = 0; tab < tabs; tab++) {
        NavToTab(tab);
        char path[256];
        snprintf(path, sizeof(path), "%s/section%d-tab%d-dbgoff.bmp", preview_dir, section, tab);
        SDL_SetRenderDrawColor(renderer, 32, 24, 16, 255);
        SDL_RenderClear(renderer);
        SettingsOverlay_Render((ArRenderRectI){0, 0, surface_width, surface_height});
        SDL_RenderPresent(renderer);
        CHECK(SDL_SaveBMP(surface, path));
      }
      CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
    }
    g_settings.show_debug_settings = true;
    SettingsOverlay_Refresh();
  }

  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, true));
  CHECK(SettingsOverlay_IsOpen());
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false));
  CHECK(!SettingsOverlay_IsOpen());
  SettingsOverlay_Open();
  CHECK(SettingsOverlay_HandleKey(SDLK_ESCAPE, true, true));
  CHECK(SettingsOverlay_IsOpen());
  CHECK(SettingsOverlay_HandleKey(SDLK_ESCAPE, true, false));
  CHECK(!SettingsOverlay_IsOpen());

  SettingsOverlay_Open();
  CheckLayerEditorSection();
  SettingsOverlay_Close();
  CheckRegionalControls(renderer, surface);
  CheckSteamDeckMenuInput();
  CheckMenuHintDevice(renderer, surface);
  CaptureRegionalReview(renderer, surface);

  /* Debug panels avoid the inspected point and can be moved without a click
   * falling through to the tool beneath them. */
  if (renderer) {
    SDL_SetRenderDrawColor(renderer, 22, 28, 34, 255);
    SDL_RenderClear(renderer);
    SettingsOverlay_RenderDebugPanel("SCENE INSPECTOR",
                                     "CLICK 474,170  WORLD $008E,$00C6\n"
                                     "GF $016C STATE $00/$00 CAM $0080,$0080 MAP $0000,$0000\n"
                                     "PPU MODE 7 BRIGHT 15 MAIN $01 SUB $00 MARGIN 0/0\n"
                                     "BG1 T$03A P1 PAL3 PIX2 CENTER MAP$7104\n"
                                     "OBJ#12 16X16 BASE$80 SUB$91 PAL4 PRI2 PIX7\n"
                                     "CANDIDATES; WINDOWS/COLOR MATH MAY MASK A LAYER\n"
                                     "LEFT INSPECT  RIGHT CLEAR  F3 DISABLE (DEBUG ON)",
                                     (ArRenderPointI){surface_width / 2, surface_height - 1});
    SDL_RenderPresent(renderer);
    const char *debug_preview = getenv("AR_OVERLAY_DEBUG_TEST_BMP");
    if (debug_preview && debug_preview[0]) CHECK(SDL_SaveBMP(surface, debug_preview));
    ArRenderRectI panel_before = {0};
    CHECK(SettingsOverlay_GetDebugPanelRect(&panel_before));
    CHECK(panel_before.y < surface_height / 2);
    CHECK(panel_before.w < surface_width - 40);
    CHECK(!SettingsOverlay_BeginDebugPanelDrag(panel_before.x + 4,
                                               panel_before.y + panel_before.h - 4));
    CHECK(SettingsOverlay_BeginDebugPanelDrag(panel_before.x + 4, panel_before.y + 4));
    CHECK(SettingsOverlay_IsDebugPanelDragging());
    SettingsOverlay_DragDebugPanel(panel_before.x + 4, surface_height / 2);
    SettingsOverlay_EndDebugPanelDrag();
    CHECK(!SettingsOverlay_IsDebugPanelDragging());
    SettingsOverlay_RenderDebugPanel("DEBUG", "FIRST LINE\nSECOND LINE",
                                     (ArRenderPointI){surface_width / 2, surface_height - 1});
    ArRenderRectI panel_after = {0};
    CHECK(SettingsOverlay_GetDebugPanelRect(&panel_after));
    CHECK(panel_after.y != panel_before.y);
    CHECK(SettingsOverlay_BeginDebugPanelDrag(panel_after.x + panel_after.w - 4,
                                              panel_after.y + panel_after.h - 4));
    CHECK(SettingsOverlay_IsDebugPanelDragging());
    SettingsOverlay_DragDebugPanel(panel_after.x + panel_after.w - 4 - panel_after.w / 4,
                                   panel_after.y + panel_after.h - 4 - panel_after.h / 4);
    SettingsOverlay_EndDebugPanelDrag();
    SettingsOverlay_RenderDebugPanel("DEBUG", "FIRST LINE\nSECOND LINE",
                                     (ArRenderPointI){surface_width / 2, surface_height - 1});
    ArRenderRectI panel_resized = {0};
    CHECK(SettingsOverlay_GetDebugPanelRect(&panel_resized));
    CHECK(panel_resized.w < panel_after.w);
    CHECK(panel_resized.h < panel_after.h);
    SettingsOverlay_HideDebugPanel();
    CHECK(!SettingsOverlay_GetDebugPanelRect(&panel_resized));
    CHECK(!SettingsOverlay_BeginDebugPanelDrag(0, 0));
  }

  TestFirstSaveSetup(settings_path, renderer, surface);
  TestSaveSlotMenu(renderer, surface);
  TestSaveSlotParentNavigation();
  TestSaveSlotRandomizerGate(renderer, surface);
  TestSaveAdvancedShortcut(renderer, surface);
  TestSaveAdvancedActions(renderer, surface);
  TestSaveSlotLocales(renderer, surface);
  CaptureSaveSlotsReleaseTour(renderer, surface);
  /* Imported gameplay uses the same preference descriptors without exposing
   * the suspended game's save/editor actions. Restore the full menu on exit. */
  SettingsOverlay_Close();
  g_settings.show_debug_settings = false;
  SettingsOverlay_Open();
  int full_sections = 0, host_sections = 0;
  CHECK(SettingsOverlay_GetNavigationState(NULL, NULL, NULL, &full_sections));
  SettingsOverlay_SetHostSettingsOnly(true);
  CHECK(SettingsOverlay_GetNavigationState(NULL, NULL, NULL, &host_sections));
  CHECK(host_sections == 6);
  CHECK(!SettingsOverlay_OpenSaveSlots(false));
  NavToSection(1); /* Action settings in the reduced navigation. */
  NavToTab(0); /* A previous preview may have left Camera selected. */
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  CHECK(!strcmp(SettingsOverlay_SelectedKey(), "graphics_preset"));
  CHECK(OverlayTouch_RowAt(1, &filter_row) && filter_row.desc == Settings_Find("diorama_mode"));
  RowToKey("diorama_mode");
  const int previous_diorama = g_settings.diorama_mode;
  for(int step=1;step<=kAction3D_Count;++step){
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
    CHECK(g_settings.diorama_mode==(previous_diorama+step)%kAction3D_Count);
  }
  /* Enabling from either direction chooses Diorama. WIP geometry remains an
   * explicit second choice, and its display notice is not serialized. */
  const SettingDesc *action_3d = Settings_Find("diorama_mode");
  const SDL_Keycode enable_keys[] = {SDLK_LEFT, SDLK_RIGHT};
  for (unsigned i = 0; i < sizeof(enable_keys) / sizeof(enable_keys[0]); ++i) {
    Settings_SetLong(action_3d, kAction3D_Off);
    CHECK(SettingsOverlay_HandleKey(enable_keys[i], true, false));
    CHECK(g_settings.diorama_mode == kAction3D_Diorama);
    VoxelSettingSave save = {0};
    const SettingsSaveHost host = {&save, CaptureVoxelSetting, DrainVoxelSetting};
    Settings_SetSaveHost(&host);
    CHECK(SettingsOverlay_HandleKey(SDLK_RIGHT, true, false));
    CHECK(g_settings.diorama_mode == kAction3D_Voxel);
    CHECK(save.submitted_voxel && save.submissions == 1 && save.drains == 0);
    CHECK(MenuFrameHash(renderer, surface, true) != MenuFrameHash(renderer, surface, false));
    CHECK(SettingsOverlay_HandleKey(SDLK_A, true, false));
    CHECK(g_settings.diorama_mode == kAction3D_Off);
    CHECK(!save.submitted_voxel && save.submissions == 2 && save.drains == 0);
    Settings_SetSaveHost(NULL);
    Settings_SetLong(action_3d, kAction3D_Voxel);
    char caption[64];
    for (int locale = 0; locale < kArUiLocale_Count; ++locale) {
      SettingsOverlay_LocalizedValue((ArUiLocale)locale, action_3d, caption, sizeof(caption));
      CHECK(strstr(caption, "WIP") != NULL);
    }
    Settings_FormatValue(action_3d, caption, sizeof(caption));
    CHECK(!strcmp(caption, "Voxel 3D"));
  }
  Settings_SetLong(action_3d, previous_diorama);
  Settings_SetImportedLevelActive(true);
  CHECK(SettingsOverlay_HandleKey(SDLK_X, true, false)); /* Back to section navigation. */
  NavToSection(host_sections - 1); /* System, in the reduced navigation. */
  CHECK(SettingsOverlay_HandleKey(SDLK_Z, true, false));
  {
    int tabs = 0;
    CHECK(SettingsOverlay_GetTabState(NULL, &tabs) && tabs == 1);
  } /* Imported games expose host tools, not AR1's Death Heim rules. */
  NavToTab(0);
  RowToKey("retry_imported_level");
  RowToKey("return_imported_world");
  for (int i = 0; i < OverlayTouch_RowCount(); ++i) {
    OverlayTouchRow row;
    CHECK(OverlayTouch_RowAt(i, &row) && row.desc != Settings_Find("take_snapshot"));
  }
  g_settings.show_debug_settings = true;
  SettingsOverlay_Refresh();
  RowToKey("take_snapshot");
  g_settings.show_debug_settings = false;
  Settings_SetImportedLevelActive(false);
  CHECK(!Settings_IsAvailable(Settings_Find("retry_imported_level")));
  CHECK(!Settings_IsAvailable(Settings_Find("return_imported_world")));
  SettingsOverlay_Close();
  SettingsOverlay_SetHostSettingsOnly(false);
  SettingsOverlay_Open();
  CHECK(SettingsOverlay_GetNavigationState(NULL, NULL, NULL, &host_sections));
  CHECK(host_sections == full_sections);
  SettingsOverlay_Close();
  SettingsOverlay_SetManualHooks(NULL);
  SettingsOverlay_Destroy();
  CheckTouchMenu();
#ifdef AR_OVERLAY_UI_FONT
  CHECK(ArHostFontResources_Destroy(&s_font_store));
#endif
  ArRenderDevice_Reset(&render_device);
  Settings_SetActionObserver(NULL);
  SDL_DestroyRenderer(renderer);
  SDL_DestroySurface(surface);
  SDL_Quit();
  remove(settings_path);
  remove(settings_temporary);

  if (s_failures) {
    fprintf(stderr, "settings overlay tests: %d failure(s)\n", s_failures);
    return 1;
  }
  fprintf(stderr, "settings overlay tests: pass\n");
  return 0;
}
