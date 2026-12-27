#define _POSIX_C_SOURCE 200809L
#include "support/test_environment.h"
#include "app/config.h"
#include "present/display_geometry.h"
#include "app/input_map.h"
#include "actraiser/actraiser_rumble.h"
#include "actraiser_game.h"
#include "actraiser/actraiser_angel_input.h"
#include "render/render_capabilities.h"
#include "app/settings.h"
#include "randomizer/randomizer.h"
#include "platform/sdl/settings_persistence_sdl.h"
#include "sim/sim3d/sim3d_camera_limits.h"
#include "sim/town/sim_town_terrain.h"
#include "app/user_data_dir.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint8 g_ram[0x20000];
/* kSettingCat_Graphics's GpuShadersActive() availability gate reads this
 * (host_video.c's real runtime state); this harness has no renderer, so it's
 * never actually true here. */
bool g_gpu_shaders_active;
/* W4-2: present.c owns the real value (latched when a renderer rejects the rim
 * mask blend mode); stubbed true here so the row's availability is exercised. */
static bool s_sim_rim_mask_supported = true;
bool Present_SimRimMaskSupported(void) { return s_sim_rim_mask_supported; }
/* Simulation and action effects use SDL's built-in additive blend. As with
 * the rim mask, present.c latches an actual backend rejection; this
 * renderer-free harness supplies the optimistic initial capability. */
static bool s_effect_renderer_supported = true;
bool Present_EffectRendererSupported(void) { return s_effect_renderer_supported; }
/* Host-side diorama geometry rebind; no renderer in this harness. */
void Diorama_OnModeChanged(void) {}
static int s_failures;
static int s_observer_calls;
static const SettingDesc *s_observer_desc;
static SettingChangeResult s_observer_result;
static int s_action_calls;
static const SettingDesc *s_action_desc;
static int s_input_action_calls;
static InputAction s_last_input_action;

#define CHECK(expr)                                                                                \
  do {                                                                                             \
    if (!(expr)) {                                                                                 \
      fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #expr);                     \
      s_failures++;                                                                                \
    }                                                                                              \
  } while (0)

static void ChangeObserved(const SettingDesc *desc, SettingChangeResult result) {
  s_observer_calls++;
  s_observer_desc = desc;
  s_observer_result = result;
}

static bool ActionObserved(const SettingDesc *desc) {
  s_action_calls++;
  s_action_desc = desc;
  return true;
}

static void InputActionObserved(InputAction action) {
  s_input_action_calls++;
  s_last_input_action = action;
}

static void ClearSettingsEnv(void) {
  Test_UnsetEnv("AR_LOCALIZATION_PACK");
  Test_UnsetEnv("AR_SESSION_WINDOW_MODE");
  Settings_ClearConfigLayer();
  for (int i = 0; i < g_setting_desc_count; i++) {
    if (g_setting_descs[i].env) Test_UnsetEnv(g_setting_descs[i].env);
  }
}

static void TestDefaultsAndMetadata(void) {
  ClearSettingsEnv();
  memset(g_ram, 0, sizeof(g_ram));
  DisplayGeometry_SetHorizontal(43, 43);
  Settings_Init();

  /* Validate registry invariants; each feature checks its own required rows. */
  CHECK(g_setting_desc_count > 0);
  for (int i = 0; i < g_setting_desc_count; i++) {
    const SettingDesc *a = &g_setting_descs[i];
    CHECK(a->key && a->key[0] && a->label && a->tooltip);
    CHECK((a->type == kSettingType_Action) == (a->field == NULL));
    CHECK((a->type == kSettingType_Action) == (a->action != kSettingAction_None));
    CHECK(a->action >= kSettingAction_None && a->action < kSettingAction_Count);
    CHECK(a->game_change_kind >= kSettingGameChange_None &&
          a->game_change_kind < kSettingGameChange_Count);
    if (a->category == kSettingCat_Enhancements)
      CHECK(a->game_change_kind != kSettingGameChange_None);
    else
      CHECK(a->game_change_kind == kSettingGameChange_None);
    CHECK(Settings_Find(a->key) == a);
    for (int j = i + 1; j < g_setting_desc_count; j++) {
      CHECK(strcmp(a->key, g_setting_descs[j].key) != 0);
      if (a->field && g_setting_descs[j].field) CHECK(a->field != g_setting_descs[j].field);
    }
    char formatted[512];
    Settings_FormatValue(a, formatted, sizeof(formatted));
    if (a->type == kSettingType_Action) {
      CHECK(!strcmp(formatted, "RUN"));
      CHECK(Settings_SetText(a, formatted) == kSettingChange_Rejected);
    } else {
      CHECK(Settings_SetText(a, formatted) == kSettingChange_Unchanged);
    }
  }
  CHECK(g_settings.display_mode == kDisplayMode_WideFull);
  CHECK(g_settings.hud_scale_percent == 0);
  CHECK(g_settings.menu_scale_percent == 0);
  CHECK(g_settings.extended_aspect == 0);
  CHECK(g_settings.diorama_vertical_extend == 64);
  CHECK(g_settings.pixel_aspect == kPixelAspect_Crt43);
  CHECK(g_settings.window_scale == 3);
  CHECK(g_settings.window_mode == kWindowMode_Windowed);
  CHECK(g_settings.picture_in_picture_corner == kPictureInPicture_BottomRight);
  CHECK(!g_settings.picture_in_picture_window);
  CHECK(!g_settings.picture_in_picture_fullscreen);
  CHECK(g_settings.refresh_mode == kRefreshMode_Vsync);
  CHECK(g_settings.gpu_interp_source_rate == kInterpolationSource_Native);
  {
    const SettingDesc *source_rate = Settings_Find("gpu_interp_source_rate");
    CHECK(source_rate && !Settings_IsAvailable(source_rate));
    g_settings.diorama_mode = true;
    CHECK(!Settings_IsAvailable(source_rate));
    g_settings.gpu_interp_enabled = true;
    CHECK(Settings_IsAvailable(source_rate));
    g_settings.gpu_interp_enabled = false;
    g_settings.diorama_mode = false;
  }
  CHECK(!g_settings.show_fps);
  CHECK(g_settings.performance_overlay == 0);
  const SettingDesc *performance = Settings_Find("performance_overlay");
  CHECK(performance && Settings_IsAvailable(performance) && Settings_IsMenuVisible(performance));
  CHECK(Settings_SetText(performance, "Detailed") == kSettingChange_Applied);
  CHECK(g_settings.performance_overlay == 2);
  CHECK(Settings_SetText(performance, "Off") == kSettingChange_Applied);
  CHECK(!g_settings.ignore_aspect_ratio);
  CHECK(g_settings.audio_enabled);
  CHECK(g_settings.audio_frequency == kAudioFrequency_Auto);
  CHECK(Settings_AudioFrequencyHz() == 0); /* 0 = device-native at open */
  CHECK(g_settings.audio_samples == 2048);
  CHECK(g_settings.audio_master_volume == 100);
  CHECK(g_settings.audio_music_volume == 100);
  CHECK(g_settings.audio_sfx_volume == 100);
  CHECK(!g_settings.audio_extended_channels);
  CHECK(g_settings.audio_dialog_blip);
  CHECK(g_settings.turbo_multiplier == 8);
  CHECK(g_settings.input_analog_angel);
  CHECK(g_settings.input_stick_deadzone == kInputStickDeadzoneDefaultPercent);
  CHECK(g_settings.warp_target == 0x0101);
  CHECK(!g_settings.scene_inspector);
  CHECK(!g_settings.sim3d_mode);
  CHECK(g_settings.sim_view_range == 0);
  {
    const SettingDesc *range = Settings_Find("sim_view_range");
    CHECK(range && range->type == kSettingType_Int && range->minval == 0 && range->maxval == 256 &&
          range->step == 16 && range->player_visible);
  }
  CHECK(!g_settings.sim3d_world_navigation);
  CHECK(g_settings.sim3d_sky_palace);
  CHECK(g_settings.sim3d_sky_palace_volumetric);
  CHECK(!Settings_IsAvailable(Settings_Find("sim3d_sky_palace_volumetric")));
  CHECK(!Settings_IsAvailable(Settings_Find("sim3d_sky_palace")));
  CHECK(g_settings.sim3d_world_navigation_lighting);
  CHECK(g_settings.sim3d_world_navigation_clouds);
  CHECK(g_settings.sim3d_world_navigation_cloud_shadows);
  CHECK(g_settings.sim3d_world_navigation_atmosphere);
  CHECK(g_settings.sim3d_world_navigation_towns);
  CHECK(g_settings.sim3d_world_navigation_relief);
  CHECK(g_settings.sim3d_world_navigation_ground_detail);
  CHECK(g_settings.sim3d_world_navigation_mountains);
  CHECK(g_settings.sim3d_globe_underlay);
  CHECK(!Settings_IsAvailable(Settings_Find("sim3d_globe_underlay")));
  /* The stage toggles are what the player's master switch resolves, so a
   * landed stage missing from these defaults is dead in normal play. They must
   * agree with kSim3DShippedFeatures; bump both as each visual gate passes. */
  CHECK(Settings_Sim3DRequestedFeatures() == kSim3DShippedFeatures);
  CHECK(g_settings.sim3d_separated_composite);
  CHECK(g_settings.sim3d_ground_projection);
  CHECK(g_settings.sim3d_voxel_preset == kSimBackgroundVoxelPreset_Balanced);
  CHECK(g_settings.sim3d_voxel_detail == kSimBackgroundVoxelDetail_High);
  CHECK(g_settings.sim3d_voxel_lod == kSimBackgroundVoxelLod_Adaptive);
  CHECK(g_settings.sim3d_voxel_shading == kSimBackgroundVoxelShading_MaterialAware);
  CHECK(g_settings.sim3d_voxel_style == kSimBackgroundVoxelStyle_Varied);
  CHECK(g_settings.sim3d_voxel_facing == kSimBackgroundVoxelFacing_PerModel);
  CHECK(g_settings.sim3d_voxel_render_scale == kSimBackgroundVoxelRenderScale_PixelClean);
  CHECK(g_settings.sim3d_object_billboards);
  CHECK(g_settings.sim3d_virtual_height);
  CHECK(g_settings.sim3d_shadows);
  CHECK(g_settings.sim3d_backdrop);
  CHECK(g_settings.sim3d_soft_shadows);
  CHECK(g_settings.sim3d_rim_light);
  CHECK(g_settings.sim3d_effect_lighting);
  CHECK(g_settings.sim3d_particles);
  CHECK(g_settings.graphics_preset == kGraphicsPreset_Classic);
  CHECK(!g_settings.action_effect_lighting);
  CHECK(!g_settings.action_effect_particles);
  CHECK(!g_settings.action_environmental_effects);
  CHECK(!g_settings.sim3d_picker_exit_ease);
  CHECK(g_settings.sim3d_diagnostic_layers == 0);
  /* Camera baseline captured from a tuned session (2026-07-22), not derived:
   * see the note on the sim3d defaults in settings.c. Distance is now a real
   * pinned zoom rather than 0, which meant "auto-fit to the scene". */
  CHECK(g_settings.sim3d_tilt_x_mrad == -575);
  CHECK(g_settings.sim3d_tilt_y_mrad == 0);
  CHECK(g_settings.sim3d_distance_x100 == 300);
  CHECK(g_settings.sim3d_landscape_height_pct == kSimTownTerrainLandscapeHeightDefaultPct);
  CHECK(g_settings.sim3d_landscape_height_pct == 40);
  const SettingDesc *landscape_height = Settings_Find("sim3d_landscape_height_pct");
  CHECK(landscape_height && landscape_height->category == kSettingCat_Simulation);
  CHECK(landscape_height && landscape_height->minval == kSimTownTerrainLandscapeHeightMinimumPct &&
        landscape_height->maxval == kSimTownTerrainLandscapeHeightMaximumPct &&
        landscape_height->step == kSimTownTerrainLandscapeHeightStepPct &&
        landscape_height->defval == kSimTownTerrainLandscapeHeightDefaultPct);
#if AR_SIM3D_TERRAIN_ELEVATION
  CHECK(landscape_height && landscape_height->player_visible);
#else
  CHECK(landscape_height && !landscape_height->player_visible);
#endif
  const SettingDesc *sim_pitch = Settings_Find("sim3d_tilt_x_mrad");
  const SettingDesc *dynamic_pitch = Settings_Find("sim3d_dyncam_baseline_tilt_x_mrad");
  CHECK(sim_pitch && sim_pitch->minval == kSim3DCameraPitchMinimumMrad &&
        sim_pitch->maxval == kSim3DCameraPitchMaximumMrad);
  CHECK(dynamic_pitch && dynamic_pitch->minval == kSim3DCameraPitchMinimumMrad &&
        dynamic_pitch->maxval == kSim3DCameraPitchMaximumMrad);
  /* D3c ships the catalogue heights unscaled; 0 is a valid "ground every
   * billboard" tuning value, so it must not double as the default. */
  CHECK(g_settings.sim3d_height_scale_x100 == 100);
  const SettingDesc *height_scale = Settings_Find("sim3d_height_scale_x100");
  CHECK(height_scale && height_scale->category == kSettingCat_Simulation);
  CHECK(height_scale && height_scale->minval == 0 && height_scale->maxval == 400 &&
        height_scale->defval == 100);
  CHECK(g_settings.save_backend == 0);
  CHECK(!g_settings.save_edit_armed && g_settings.save_autobackup);
  CHECK(g_settings.save_editor_page == kSaveEditorPage_Actions);
  for (int i = 0; i < 6; i++)
    CHECK(g_settings.save_region_progress[i] == kSaveProgressEdit_LeaveAsIs);
  CHECK(g_settings.save_master_level == 0 && g_settings.save_master_hp == 0 &&
        g_settings.save_master_mp == 0 && g_settings.save_lives == 0 &&
        g_settings.save_angel_sp_current == 0 && g_settings.save_angel_sp_max == 0 &&
        g_settings.save_angel_hp_current == 0 && g_settings.save_angel_hp_max == 0 &&
        g_settings.save_message_speed == 0);
  CHECK(!g_settings.save_player_name[0]);
  CHECK(g_settings.save_professional_mode == 0 && g_settings.save_death_heim_state == 0 &&
        g_settings.save_equipped_magic == 0);
  for (int i = 0; i < 4; i++)
    CHECK(g_settings.save_magic_slots[i] == 0);
  for (int i = 0; i < 8; i++)
    CHECK(g_settings.save_item_slots[i] == 0);
  for (int region = 0; region < 6; region++)
    for (int act = 0; act < 2; act++)
      CHECK(g_settings.save_scores[region][act] == 0);
  CHECK(g_settings.ws_action && g_settings.ws_sim && g_settings.ws_sprites);
  CHECK(g_settings.cheat_inf_mp == 0);
  CHECK(!g_settings.cheat_moonjump);
  CHECK(g_settings.cheat_moonjump_speed == 6);
  CHECK(Settings_VisibleX0() == 0);
  CHECK(Settings_VisibleWidth() == 342);

  const SettingDesc *display = Settings_Find("display_mode");
  const SettingDesc *hp = Settings_Find("cheat_inf_hp");
  const SettingDesc *volume = Settings_Find("audio_master_volume");
  const SettingDesc *music_volume = Settings_Find("audio_music_volume");
  const SettingDesc *sfx_volume = Settings_Find("audio_sfx_volume");
  const SettingDesc *extended_channels = Settings_Find("audio_extended_channels");
  const SettingDesc *warp = Settings_Find("warp_target");
  const SettingDesc *warp_action = Settings_Find("warp_now");
  const SettingDesc *save_state_action = Settings_Find("save_state");
  const SettingDesc *load_state_action = Settings_Find("load_state");
  const SettingDesc *pause_action = Settings_Find("toggle_pause");
  const SettingDesc *restart_action = Settings_Find("restart_game");
  const SettingDesc *exit_action = Settings_Find("exit_desktop");
  const SettingDesc *music = Settings_Find("music_replacements");
  const SettingDesc *frequency = Settings_Find("audio_frequency");
  const SettingDesc *screen_ratio = Settings_Find("extended_aspect");
  const SettingDesc *stretch = Settings_Find("ignore_aspect_ratio");
  const SettingDesc *legacy_bg_refresh = Settings_Find("ws_bgrefresh");
  const SettingDesc *bridge_limit = Settings_Find("fix_bridge_limit");
  const SettingDesc *aitos_event_queue = Settings_Find("fix_aitos_event_queue");
  const SettingDesc *remember_town = Settings_Find("remember_last_town");
  const SettingDesc *windmill_wind_stop = Settings_Find("fix_windmill_wind_stop");
  const SettingDesc *turbo = Settings_Find("turbo_multiplier");
  const SettingDesc *save_backend = Settings_Find("save_backend");
  const SettingDesc *save_fillmore = Settings_Find("save_prog_fillmore");
  const SettingDesc *save_page = Settings_Find("save_editor_page");
  const SettingDesc *save_apply = Settings_Find("save_apply_persist");
  const SettingDesc *inspector = Settings_Find("scene_inspector");
  const SettingDesc *dump_assets = Settings_Find("dump_scene_assets");
  const SettingDesc *sim_mode = Settings_Find("sim3d_mode");
  const SettingDesc *flat_maps[] = {Settings_Find("hd_mode7"), Settings_Find("hd_town_filter")};
  for (unsigned i = 0; i < 2; ++i) {
    CHECK(flat_maps[i] && flat_maps[i]->category == kSettingCat_Display);
    CHECK(Settings_IsMenuVisible(flat_maps[i]) && !Settings_IsDebugOnly(flat_maps[i]));
    CHECK(Settings_IsAvailable(flat_maps[i]));
  }
  CHECK(flat_maps[0]->defval == 1 && flat_maps[1]->defval == 0);
  const SettingDesc *church = Settings_Find("sim3d_church");
  CHECK(church && church->category == kSettingCat_Simulation);
  CHECK(!Settings_IsDebugOnly(church) && Settings_IsMenuVisible(church));
  CHECK(church->defval == 0);
  {
    const bool mode = g_settings.sim3d_mode, selected = g_settings.sim3d_church;
    g_settings.sim3d_mode = false;
    g_settings.sim3d_church = true;
    CHECK(!Settings_IsAvailable(church) && !Sim3D_ChurchIsOn());
    g_settings.sim3d_mode = true;
    CHECK(Settings_IsAvailable(church) && Sim3D_ChurchIsOn());
    g_settings.sim3d_mode = mode;
    g_settings.sim3d_church = selected;
  }
  const SettingDesc *world_navigation = Settings_Find("sim3d_world_navigation");
  const SettingDesc *world_navigation_lighting = Settings_Find("sim3d_world_navigation_lighting");
  const SettingDesc *world_navigation_clouds = Settings_Find("sim3d_world_navigation_clouds");
  const SettingDesc *sim_reset = Settings_Find("sim3d_reset_camera");
  CHECK(display && display->type == kSettingType_Enum);
  CHECK(display && display->enum_count == kDisplayMode_PresetCount);
  CHECK(display && display->apply == kApply_Callback);
  CHECK(volume && volume->category == kSettingCat_Audio);
  CHECK(volume && volume->apply == kApply_Callback);
  CHECK(volume && volume->minval == 0 && volume->maxval == 100 && volume->step == 5);
  CHECK(music_volume && music_volume->category == kSettingCat_Audio &&
        music_volume->apply == kApply_Callback && music_volume->minval == 0 &&
        music_volume->maxval == 100 && music_volume->step == 5);
  CHECK(sfx_volume && sfx_volume->category == kSettingCat_Audio &&
        sfx_volume->apply == kApply_Callback && sfx_volume->minval == 0 &&
        sfx_volume->maxval == 100 && sfx_volume->step == 5);
  CHECK(extended_channels && extended_channels->category == kSettingCat_Audio &&
        extended_channels->type == kSettingType_Bool && extended_channels->apply == kApply_Restart);
  CHECK(warp && warp->type == kSettingType_Custom);
  CHECK(!Settings_IsMenuVisible(warp));
  CHECK(!Settings_IsMenuVisible(warp_action));
  CHECK(!Settings_IsMenuVisible(save_state_action));
  CHECK(!Settings_IsMenuVisible(load_state_action));
  CHECK(pause_action && pause_action->type == kSettingType_Action &&
        pause_action->apply == kApply_Action);
  CHECK(restart_action && restart_action->type == kSettingType_Action);
  CHECK(exit_action && exit_action->type == kSettingType_Action);
  CHECK(music && music->apply == kApply_Callback);
  CHECK(frequency && frequency->type == kSettingType_Enum &&
        frequency->enum_count == kAudioFrequency_Count && frequency->apply == kApply_Restart);
  CHECK(screen_ratio && screen_ratio->category == kSettingCat_Display);
  CHECK(stretch && stretch->category == kSettingCat_Display);
  CHECK(!Settings_IsMenuVisible(stretch));
  CHECK(legacy_bg_refresh && legacy_bg_refresh->category == kSettingCat_Widescreen);
  CHECK(!Settings_IsMenuVisible(legacy_bg_refresh));
  CHECK(!Settings_IsMenuVisible(Settings_Find("uncapped_framerate")));
  CHECK(!Settings_IsMenuVisible(Settings_Find("sim3d_picker_exit_ease")));
  /* Screen ratio > Stretch derives the ignore-aspect field the runtime reads. */
  CHECK(Settings_SetLong(screen_ratio, kScreenAspect_Stretch) == kSettingChange_Applied);
  CHECK(g_settings.ignore_aspect_ratio);
  CHECK(Settings_SetLong(screen_ratio, kScreenAspect_169) == kSettingChange_Applied);
  CHECK(!g_settings.ignore_aspect_ratio);
  /* Transient host-display status is not part of the settings layer:
   * refresh_mode formats as its plain persisted enum label. */
  const SettingDesc *refresh = Settings_Find("refresh_mode");
  CHECK(refresh && refresh->type == kSettingType_Enum);
  CHECK(!strcmp(refresh->enum_labels[kRefreshMode_Uncapped], "Uncapped"));
  CHECK(!strcmp(refresh->enum_labels[kRefreshMode_Unlimited], "Unlimited"));
  char refresh_value[32];
  Settings_FormatValue(refresh, refresh_value, sizeof(refresh_value));
  CHECK(!strcmp(refresh_value, "Vsync"));
  CHECK(bridge_limit && bridge_limit->category == kSettingCat_Enhancements &&
        bridge_limit->game_change_kind == kSettingGameChange_QualityOfLife);
  CHECK(remember_town && remember_town->category == kSettingCat_Enhancements &&
        remember_town->game_change_kind == kSettingGameChange_QualityOfLife &&
        remember_town->type == kSettingType_Bool && remember_town->defval == 1 &&
        !remember_town->sticky && Settings_IsMenuVisible(remember_town));
  CHECK(g_settings.remember_last_town);
  CHECK(Settings_SetLong(remember_town, 0) == kSettingChange_Applied);
  CHECK(!g_settings.remember_last_town);
  CHECK(Settings_SetLong(remember_town, 1) == kSettingChange_Applied);
  CHECK(aitos_event_queue && aitos_event_queue->category == kSettingCat_Enhancements &&
        aitos_event_queue->type == kSettingType_Bool && aitos_event_queue->defval == 0 &&
        !aitos_event_queue->sticky &&
        aitos_event_queue->game_change_kind == kSettingGameChange_OriginalBugFix);
  CHECK(windmill_wind_stop &&
        windmill_wind_stop->game_change_kind == kSettingGameChange_OriginalBugFix);
  CHECK(turbo && turbo->game_change_kind == kSettingGameChange_QualityOfLife);
  CHECK(inspector && inspector->category == kSettingCat_Inspector);
  CHECK(dump_assets && dump_assets->category == kSettingCat_Inspector &&
        dump_assets->type == kSettingType_Action);
  CHECK(sim_mode && sim_mode->category == kSettingCat_Simulation);
  CHECK(world_navigation && world_navigation->category == kSettingCat_Simulation &&
        world_navigation->type == kSettingType_Bool);
  CHECK(world_navigation_lighting && world_navigation_clouds);
  CHECK(!Settings_IsAvailable(world_navigation_lighting));
  CHECK(!Settings_IsAvailable(world_navigation_clouds));
  /* Camera rows (and the reset that restores them) are their own tab of the
   * Town 3D section, separate from the stage toggles. */
  CHECK(sim_reset && sim_reset->category == kSettingCat_SimCamera &&
        sim_reset->type == kSettingType_Action);
  CHECK(Settings_CategoryIsSim3D(kSettingCat_SimCamera) &&
        Settings_CategoryIsSim3D(kSettingCat_Simulation) &&
        !Settings_CategoryIsSim3D(kSettingCat_Display));

  /* Debug classification: the 3D numeric dials, internal A/B toggles, the SIM
   * diagnostic mask, and the inspector are developer-only; master toggles,
   * major on/off effects, camera mode, and unrelated settings are not. The
   * switch that reveals them is itself never hidden. */
  CHECK(Settings_IsDebugOnly(Settings_Find("sim3d_tilt_x_mrad")));
  CHECK(Settings_IsDebugOnly(Settings_Find("sim3d_shadow_opacity_pct")));
#if AR_SIM3D_TERRAIN_ELEVATION
  CHECK(!Settings_IsDebugOnly(Settings_Find("sim3d_landscape_height_pct")));
#else
  CHECK(Settings_IsDebugOnly(Settings_Find("sim3d_landscape_height_pct")));
#endif
  CHECK(Settings_IsDebugOnly(Settings_Find("sim3d_diagnostic_layers")));
  CHECK(Settings_IsDebugOnly(Settings_Find("sim3d_separated_composite")));
  CHECK(Settings_IsDebugOnly(Settings_Find("diorama_depth_shade")));
  CHECK(Settings_IsDebugOnly(Settings_Find("diorama_layer_bg2")));
  CHECK(!Settings_IsDebugOnly(Settings_Find("diorama_reactive_strength")));
  CHECK(!Settings_IsDebugOnly(Settings_Find("sim3d_reactive_strength")));
  CHECK(Settings_IsDebugOnly(Settings_Find("scene_inspector")));
  CHECK(Settings_IsDebugOnly(Settings_Find("dump_scene_assets")));
  /* The CRT knobs are the exception to the "numeric dial = developer" rule:
   * how much curvature or scanline depth reads right is taste and depends on
   * the display, so every row on that tab is player-facing. */
  for (int i = 0; i < g_setting_desc_count; i++) {
    const SettingDesc *crt = &g_setting_descs[i];
    if (crt->category != kSettingCat_Crt) continue;
    CHECK(!Settings_IsDebugOnly(crt));
  }
  CHECK(!Settings_IsDebugOnly(Settings_Find("crt_curvature_x100")));
  CHECK(!Settings_IsDebugOnly(Settings_Find("crt_brightness_x100")));
  CHECK(!Settings_IsDebugOnly(Settings_Find("sim3d_mode")));
  CHECK(!Settings_IsDebugOnly(Settings_Find("sim_view_range")));
  CHECK(!Settings_IsDebugOnly(Settings_Find("sim3d_world_navigation")));
  CHECK(!Settings_IsDebugOnly(Settings_Find("sim3d_world_navigation_lighting")));
  CHECK(!Settings_IsDebugOnly(Settings_Find("sim3d_world_navigation_clouds")));
  CHECK(!Settings_IsDebugOnly(Settings_Find("sim3d_shadows")));
  CHECK(!Settings_IsDebugOnly(Settings_Find("sim3d_camera_mode")));
  CHECK(!Settings_IsDebugOnly(Settings_Find("diorama_skybox")));
  CHECK(!Settings_IsDebugOnly(Settings_Find("show_debug_settings")));
  CHECK(!Settings_IsDebugOnly(Settings_Find("audio_master_volume")));
  CHECK(!Settings_IsDebugOnly(Settings_Find("hud_scale_percent")));
  CHECK(save_backend && save_backend->category == kSettingCat_Save &&
        save_backend->apply == kApply_Restart);
  CHECK(save_fillmore && save_fillmore->apply == kApply_Save &&
        save_fillmore->enum_count == kSaveProgressEdit_Count);
  CHECK(save_page && save_page->enum_count == kSaveEditorPage_Count &&
        save_page->apply == kApply_Passive);
  /* Payload rows are paged; the backend/apply controls live only on Actions. */
  g_settings.save_editor_page = kSaveEditorPage_Progress;
  CHECK(Settings_IsMenuVisible(save_fillmore));
  SettingDesc renamed_progress = *save_fillmore;
  renamed_progress.key = "town_completion";
  CHECK(Settings_IsMenuVisible(&renamed_progress));
  CHECK(!Settings_IsMenuVisible(Settings_Find("save_master_level")));
  CHECK(!Settings_IsMenuVisible(save_backend));
  g_settings.save_editor_page = kSaveEditorPage_Actions;
  CHECK(Settings_IsMenuVisible(save_backend));
  CHECK(!Settings_IsMenuVisible(save_fillmore));
  CHECK(save_apply && save_apply->type == kSettingType_Action &&
        save_apply->category == kSettingCat_Save);
  CHECK(hp && Settings_IsAvailable(hp));
  for (int i = 0; i < g_setting_desc_count; i++)
    if (g_setting_descs[i].category == kSettingCat_Cheats)
      CHECK(Settings_IsAvailable(&g_setting_descs[i]));
  g_ram[0x18] = 1;
  CHECK(hp && Settings_IsAvailable(hp));
  CHECK(!strcmp(Settings_CategoryName(kSettingCat_Widescreen), "Widescreen"));
  CHECK(!strcmp(Settings_CategoryName(kSettingCat_Simulation), "Simulation"));
  CHECK(!strcmp(Settings_CategoryName(kSettingCat_Extras), "Tools"));
  CHECK(!strcmp(Settings_CategoryName(kSettingCat_Inspector), "Inspector"));
  CHECK(!strcmp(Settings_ApplyKindName(kApply_Restart), "Restart required"));
  CHECK(!strcmp(Settings_ApplyKindName(kApply_Save), "Staged save edit"));
  CHECK(!strcmp(Settings_ChangeResultName(kSettingChange_Applied), "applied"));
  Settings_SetActionObserver(ActionObserved);
  s_action_calls = 0;
  CHECK(Settings_InvokeAction(pause_action));
  CHECK(s_action_calls == 1 && s_action_desc == pause_action);
  CHECK(Settings_InvokeAction(restart_action));
  CHECK(s_action_calls == 2 && s_action_desc == restart_action);
  CHECK(Settings_InvokeAction(exit_action));
  CHECK(s_action_calls == 3 && s_action_desc == exit_action);
  Settings_SetActionObserver(NULL);
}

static void TestSim3DEnvironmentLabels(void) {
  ClearSettingsEnv();
  Test_SetEnv("AR_SIM3D", "on", 1);
  Test_SetEnv("AR_SIM3D_WORLD_NAV", "on", 1);
  Test_SetEnv("AR_SIM3D_WORLD_NAV_LIGHTING", "off", 1);
  Test_SetEnv("AR_SIM3D_WORLD_NAV_CLOUDS", "on", 1);
  Test_SetEnv("AR_SIM3D_WORLD_NAV_CLOUD_SHADOWS", "off", 1);
  Test_SetEnv("AR_SIM3D_WORLD_NAV_ATMOSPHERE", "off", 1);
  Test_SetEnv("AR_SIM3D_WORLD_NAV_TOWNS", "off", 1);
  Test_SetEnv("AR_SIM3D_WORLD_NAV_RELIEF", "off", 1);
  Test_SetEnv("AR_SIM3D_WORLD_NAV_GROUND_DETAIL", "off", 1);
  Test_SetEnv("AR_SIM3D_WORLD_NAV_MOUNTAINS", "off", 1);
  Test_SetEnv("AR_SIM3D_SHADOWS", "off", 1);
  Test_SetEnv("AR_SIM3D_HEIGHT", "off", 1);
  Test_SetEnv("AR_SIM3D_PITCH", "350", 1);
  Settings_Init();
  CHECK(g_settings.sim3d_mode);
  CHECK(g_settings.sim3d_world_navigation);
  CHECK(!g_settings.sim3d_world_navigation_cloud_shadows);
  CHECK(!g_settings.sim3d_world_navigation_atmosphere);
  CHECK(!g_settings.sim3d_world_navigation_towns);
  CHECK(!g_settings.sim3d_world_navigation_relief);
  CHECK(!g_settings.sim3d_world_navigation_ground_detail);
  CHECK(!g_settings.sim3d_world_navigation_mountains);
  const char *navigation_gates[] = {
      "sim3d_sky_palace",
      "sim3d_sky_palace_volumetric",
      "sim3d_world_navigation_cloud_shadows",
      "sim3d_world_navigation_atmosphere",
      "sim3d_world_navigation_towns",
      "sim3d_world_navigation_relief",
      "sim3d_world_navigation_ground_detail",
      "sim3d_world_navigation_mountains",
  };
  for (unsigned i = 0; i < sizeof(navigation_gates) / sizeof(navigation_gates[0]); i++) {
    const SettingDesc *desc = Settings_Find(navigation_gates[i]);
    CHECK(desc && Settings_IsMenuVisible(desc) && desc->type == kSettingType_Bool);
    CHECK(Settings_IsAvailable(desc) && !Settings_IsDebugOnly(desc));
  }
  CHECK(!g_settings.sim3d_world_navigation_lighting);
  const SettingDesc *volume_clouds = Settings_Find("sim3d_sky_palace_volumetric");
  CHECK(Settings_IsAvailable(volume_clouds));
  g_settings.sim3d_sky_palace = false;
  CHECK(!Settings_IsAvailable(volume_clouds));
  g_settings.sim3d_sky_palace = true;
  g_settings.sim3d_world_navigation_clouds = false;
  CHECK(!Settings_IsAvailable(volume_clouds));
  g_settings.sim3d_world_navigation_clouds = true;
  CHECK(g_settings.sim3d_world_navigation_clouds);
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_world_navigation_lighting")));
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_world_navigation_clouds")));
  /* Shared atmosphere rows must remain usable when navigation is the only
   * 3D master. Town-only cull shape controls stay unavailable. */
  g_settings.sim3d_mode = false;
  g_settings.sim3d_world_navigation_towns = true;
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_voxel_preset")));
  const int old_preset = g_settings.sim3d_voxel_preset;
  g_settings.sim3d_voxel_preset = kSimBackgroundVoxelPreset_Custom;
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_voxel_detail")));
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_voxel_style")));
  CHECK(!Settings_IsAvailable(Settings_Find("sim3d_voxel_lod")));
  g_settings.sim3d_voxel_preset = old_preset;
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_backdrop")));
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_backdrop_strength_pct")));
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_cull_haze")));
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_underlay_haze_pct")));
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_cull_haze_lead_px")));
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_underlay_defocus_pct")));
#if AR_SIM3D_TERRAIN_ELEVATION
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_landscape_height_pct")));
#else
  CHECK(!Settings_IsAvailable(Settings_Find("sim3d_landscape_height_pct")));
#endif
  CHECK(!Settings_IsAvailable(Settings_Find("sim3d_cull_dim_pct")));
  CHECK(!Settings_IsAvailable(Settings_Find("sim3d_cull_corner_px")));
  g_settings.sim3d_mode = true;
  /* Turning stages off by name is the only way to select a profile now, and
   * the fold must drop exactly those bits. */
  CHECK(!g_settings.sim3d_shadows && !g_settings.sim3d_virtual_height);
  CHECK(Settings_Sim3DRequestedFeatures() ==
        (kSimFeature_SeparatedComposite | kSimFeature_GroundProjection |
         kSimFeature_ObjectBillboards | kSimFeature_SoftShadows | kSimFeature_RimLight |
         kSimFeature_WorldUnderlay | kSimFeature_GlobeUnderlay | kSimFeature_CloudShroud |
         kSimFeature_CullHaze | kSimFeature_Backdrop | kSimFeature_EffectLighting |
         kSimFeature_Particles));
  CHECK(g_settings.sim3d_tilt_x_mrad == kSim3DCameraPitchMaximumMrad);
  ClearSettingsEnv();
}

static void TestConnectedWorldDefaults(void) {
  ClearSettingsEnv();
  Settings_Init();
  const SettingDesc *globe = Settings_Find("sim3d_globe_underlay");
  CHECK(globe && globe->defval == 1 && !Settings_IsDebugOnly(globe));
  CHECK(g_settings.sim3d_globe_underlay && !Settings_IsAvailable(globe));
  g_settings.sim3d_mode = true;
  CHECK(Settings_IsAvailable(globe));
  CHECK(!g_settings.sim3d_world_navigation); /* independent opt-in */
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_world_navigation_towns")));
  CHECK(Settings_Sim3DRequestedFeatures() & kSimFeature_GlobeUnderlay);
  CHECK(Settings_SetText(globe, "Off") == kSettingChange_Applied);
  CHECK(!(Settings_Sim3DRequestedFeatures() & kSimFeature_GlobeUnderlay));
  CHECK(!Settings_IsAvailable(Settings_Find("sim3d_world_navigation_towns")));
  CHECK(Settings_SetText(globe, "On") == kSettingChange_Applied);
  g_settings.sim3d_voxel_preset = kSimBackgroundVoxelPreset_Off;
  CHECK(!Settings_IsAvailable(globe));
  CHECK(!(Settings_Sim3DRequestedFeatures() & kSimFeature_GlobeUnderlay));
  g_settings.sim3d_voxel_preset = kSimBackgroundVoxelPreset_Balanced;
  g_settings.sim3d_world_underlay = false;
  CHECK(!Settings_IsAvailable(globe));
  g_settings.sim3d_world_underlay = true;
  g_settings.sim3d_ground_projection = false;
  CHECK(!Settings_IsAvailable(globe));
  Settings_Init();
}

static bool WriteTextFile(const char *path, const char *text) {
  FILE *file = fopen(path, "w");
  if (!file) return false;
  bool ok = fputs(text, file) >= 0;
  if (fclose(file) != 0) ok = false;
  return ok;
}

static bool FileContains(const char *path, const char *needle) {
  FILE *file = fopen(path, "r");
  if (!file) return false;
  char buffer[16384];
  size_t size = fread(buffer, 1, sizeof(buffer) - 1, file);
  buffer[size] = 0;
  fclose(file);
  return strstr(buffer, needle) != NULL;
}

static void TestDisabledTownBillboards(void) {
  const char *path = "actraiser-disabled-town-billboards-test.ini";
  ClearSettingsEnv();
  CHECK(WriteTextFile(path, "sim3d_voxel_preset = Billboards\n"));
  Settings_InitWithFile(path);
  CHECK(g_settings.sim3d_voxel_preset == kSimBackgroundVoxelPreset_Performance);
  const SettingDesc *preset = Settings_Find("sim3d_voxel_preset");
  CHECK(!Settings_ValueAvailable(preset, kSimBackgroundVoxelPreset_Billboards));
  CHECK(Settings_ValueAvailable(preset, kSimBackgroundVoxelPreset_Performance));
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "sim3d_voxel_preset = Performance"));
  CHECK(WriteTextFile(path, "sim3d_voxel_preset = 5\n"));
  Settings_InitWithFile(path);
  CHECK(g_settings.sim3d_voxel_preset == kSimBackgroundVoxelPreset_Performance);
  Test_SetEnv("AR_SIM3D_VOXEL_PRESET", "Billboards", 1);
  Settings_Init();
  CHECK(g_settings.sim3d_voxel_preset == kSimBackgroundVoxelPreset_Performance);
  ClearSettingsEnv();
  remove(path);
}

typedef struct DeferredSettingsProbe {
  char *text;
  size_t size;
  const char *path;
  unsigned submissions, drains;
  bool fail_write, reject_submit;
} DeferredSettingsProbe;

static bool CaptureDeferredSettings(void *context, const char *path, const char *text,
                                    size_t size) {
  DeferredSettingsProbe *probe = context;
  CHECK(!strcmp(path, probe->path));
  if (probe->reject_submit) return false;
  free(probe->text);
  probe->text = malloc(size + 1);
  CHECK(probe->text);
  memcpy(probe->text, text, size);
  probe->text[size] = 0;
  probe->size = size;
  ++probe->submissions;
  return true;
}

static bool DrainDeferredSettings(void *context) {
  DeferredSettingsProbe *probe = context;
  ++probe->drains;
  const bool ok = !probe->text || (!probe->fail_write &&
                                   Settings_WriteSnapshot(probe->path, probe->text, probe->size));
  free(probe->text);
  probe->text = NULL;
  return ok;
}

static void TestDeferredSettingsSnapshot(void) {
  const char *path = "actraiser-settings-deferred-test.ini";
  ClearSettingsEnv();
  Settings_SetPersistenceEnabled(true);
  Settings_Init();
  DeferredSettingsProbe probe = {.path = path};
  const SettingsSaveHost host = {&probe, CaptureDeferredSettings, DrainDeferredSettings};
  Settings_SetSaveHost(&host);
  g_settings.audio_master_volume = 20;
  CHECK(Settings_SaveDeferred(path));
  CHECK(probe.submissions == 1 && probe.drains == 0);
  g_settings.audio_master_volume = 80;
  CHECK(DrainDeferredSettings(&probe));
  CHECK(FileContains(path, "audio_master_volume = 20%\n"));
  CHECK(Settings_SaveDeferred(path));
  g_settings.audio_master_volume = 65;
  CHECK(Settings_Save(path)); /* queued 80 is superseded by the synchronous 65 */
  CHECK(probe.submissions == 3);
  CHECK(probe.drains == 2 && !probe.text);
  CHECK(FileContains(path, "audio_master_volume = 65%\n"));
  probe.fail_write = true;
  CHECK(Settings_SaveDeferred(path));
  CHECK(!host.drain(host.context));
  probe.fail_write = false;
  g_settings.audio_master_volume = 45;
  CHECK(Settings_Save(path)); /* A failed older snapshot must not block retry. */
  CHECK(FileContains(path, "audio_master_volume = 45%\n"));
  CHECK(probe.submissions == 5);
  probe.reject_submit = true;
  CHECK(!Settings_Save(path));
  CHECK(!Settings_SaveDeferred(path));
  Settings_SetPersistenceEnabled(false);
  CHECK(Settings_SaveDeferred(path));
  CHECK(probe.submissions == 5);
  Settings_SetSaveHost(NULL);
  Settings_SetPersistenceEnabled(true);
  remove(path);
}

static void TestSettingsWriterRecovery(void) {
  const char *directory = "actraiser-settings-recovery-test";
  const char *path = "actraiser-settings-recovery-test/settings.ini";
  ClearSettingsEnv();
  Settings_Init();
  Settings_SetPersistenceEnabled(true);
  CHECK(SDL_Init(0));
  SDL_PathInfo info;
  /* A missing parent deterministically fails staging on every platform. */
  const bool exists = SDL_GetPathInfo(directory, &info);
  CHECK(!exists);
  if (exists) {
    SDL_Quit();
    return;
  }
  SettingsPersistence *writer = SettingsPersistence_Create();
  CHECK(writer);
  if (!writer) {
    SDL_Quit();
    return;
  }
  const SettingsSaveHost host = SettingsPersistence_Host(writer);
  Settings_SetSaveHost(&host);
  g_settings.audio_master_volume = 20;
  CHECK(Settings_SaveDeferred(path));
  CHECK(!host.drain(host.context));
  CHECK(SDL_CreateDirectory(directory));
  g_settings.audio_master_volume = 65;
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "audio_master_volume = 65%\n"));
  const SettingsPersistenceReport report = SettingsPersistence_TakeReport(writer);
  CHECK(report.writes == 2 && !report.failed);
  /* Match the app shutdown decision. A recovered failure must not cause a
   * second save that persists a later, deliberately unsaved live value. */
  g_settings.audio_master_volume = 90;
  const bool drained = SettingsPersistence_Destroy(writer);
  Settings_SetSaveHost(NULL);
  CHECK(drained);
  if (!drained) CHECK(Settings_Save(path));
  CHECK(FileContains(path, "audio_master_volume = 65%\n"));
  remove(path);
  CHECK(SDL_RemovePath(directory));
  /* The converse matters too: a failed synchronous write must remain visible
   * at shutdown, and rejection of a different destination cannot erase it. */
  writer = SettingsPersistence_Create();
  CHECK(writer);
  if (writer) {
    const SettingsSaveHost retry_host = SettingsPersistence_Host(writer);
    Settings_SetSaveHost(&retry_host);
    CHECK(!Settings_Save(path));
    CHECK(!Settings_Save("actraiser-settings-other-test.ini"));
    CHECK(!SettingsPersistence_Destroy(writer));
    Settings_SetSaveHost(NULL);
  }
  SDL_Quit();
}

static void TestLandscapeHeightDefaultAndPersistence(void) {
  const char *path = "actraiser-settings-landscape-default-test.ini";
  ClearSettingsEnv();
  Settings_SetPersistenceEnabled(true);
  CHECK(WriteTextFile(path, "# no landscape preference\n"));
  Settings_InitWithFile(path);
  CHECK(g_settings.sim3d_landscape_height_pct == 40);
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "sim3d_landscape_height_pct = 40"));

  /* A new factory baseline must not migrate explicit older preferences. */
  CHECK(WriteTextFile(path, "sim3d_landscape_height_pct = 100\n"));
  Settings_InitWithFile(path);
  CHECK(g_settings.sim3d_landscape_height_pct == 100);
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "sim3d_landscape_height_pct = 100"));
  Test_SetEnv("AR_SIM3D_LANDSCAPE_HEIGHT", "75", 1);
  Settings_InitWithFile(path);
  CHECK(g_settings.sim3d_landscape_height_pct == 75);
  ClearSettingsEnv();
  Settings_InitWithFile(path);
  CHECK(g_settings.sim3d_landscape_height_pct == 100);
#if AR_SIM3D_TERRAIN_ELEVATION
  CHECK(Settings_Reset(Settings_Find("sim3d_landscape_height_pct")) == kSettingChange_Applied);
  CHECK(g_settings.sim3d_landscape_height_pct == 40);
#endif
  remove(path);
}

static void TestFogDefaultsAndPersistence(void) {
  const char *path = "actraiser-settings-fog-default-test.ini";
  static const struct {
    const char *key;
    long shipping;
    long previous;
  } changed[] = {
      {"sim3d_underlay_haze_pct", 20, 40}, {"sim3d_cloud_inset_px", 48, 80},
      {"sim3d_cull_haze_pct", 0, 10},      {"sim3d_cull_dim_pct", 30, 35},
      {"sim3d_cull_corner_px", 0, 96},     {"sim3d_underlay_defocus_pct", 0, 40},
  };
  ClearSettingsEnv();
  Settings_SetPersistenceEnabled(true);
  CHECK(WriteTextFile(path, "# no fog preferences\n"));
  Settings_InitWithFile(path);
  CHECK(g_settings.sim3d_cloud_shroud);
  CHECK(g_settings.sim3d_cull_haze);
  CHECK(g_settings.sim3d_cull_lift_inset);
  CHECK(g_settings.sim3d_cloud_opacity_pct == 35);
  CHECK(g_settings.sim3d_cloud_falloff_px == 96);
  CHECK(g_settings.sim3d_cull_lead_px == 48);
  CHECK(g_settings.sim3d_cull_haze_lead_px == 16);
  CHECK(g_settings.sim3d_cloud_altitude_px == 72);
  CHECK(g_settings.sim3d_cloud_drift_pct == 100);
  CHECK(Settings_Save(path));
  Settings_InitWithFile(path);
  for (size_t i = 0; i < sizeof(changed) / sizeof(changed[0]); ++i) {
    const SettingDesc *desc = Settings_Find(changed[i].key);
    CHECK(desc && desc->type == kSettingType_Int);
    if (!desc) continue;
    CHECK(desc->defval == changed[i].shipping);
    CHECK(*(int *)desc->field == changed[i].shipping);
    char line[128];
    snprintf(line, sizeof(line), "%s = %ld\n", changed[i].key, changed[i].shipping);
    CHECK(FileContains(path, line));
  }

  /* Explicit pre-update preferences must survive loading and saving. Missing
   * keys alone inherit the new baseline; this is not a settings migration. */
  CHECK(WriteTextFile(path, "sim3d_mode = On\n"
                            "sim3d_underlay_haze_pct = 40\n"
                            "sim3d_cloud_inset_px = 80\n"
                            "sim3d_cull_haze_pct = 10\n"
                            "sim3d_cull_dim_pct = 35\n"
                            "sim3d_cull_corner_px = 96\n"
                            "sim3d_underlay_defocus_pct = 40\n"));
  Settings_InitWithFile(path);
  CHECK(Settings_Save(path));
  Settings_InitWithFile(path);
  for (size_t i = 0; i < sizeof(changed) / sizeof(changed[0]); ++i) {
    const SettingDesc *desc = Settings_Find(changed[i].key);
    if (!desc) continue;
    CHECK(*(int *)desc->field == changed[i].previous);
    CHECK(Settings_Reset(desc) == kSettingChange_Applied);
    CHECK(*(int *)desc->field == changed[i].shipping);
  }

  /* Environment overrides still win, including zero; they must not rewrite
   * an existing saved preference just because defaults changed. */
  Test_SetEnv("AR_SIM3D_CULL_CORNER", "0", 1);
  Test_SetEnv("AR_SIM3D_CULL_DIM", "55", 1);
  Settings_InitWithFile(path);
  CHECK(g_settings.sim3d_cull_corner_px == 0);
  CHECK(g_settings.sim3d_cull_dim_pct == 55);
  ClearSettingsEnv();
  Settings_InitWithFile(path);
  CHECK(g_settings.sim3d_cull_corner_px == 96);
  CHECK(g_settings.sim3d_cull_dim_pct == 35);
  remove(path);
}

static void TestSessionWindowMode(void) {
  const char *path = "actraiser-settings-session-window-test.ini";
  ClearSettingsEnv();
  CHECK(WriteTextFile(path, "window_mode = Fullscreen\n"));

  Test_SetEnv("AR_SESSION_WINDOW_MODE", "Borderless", 1);
  Settings_InitWithFile(path);
  CHECK(g_settings.window_mode == kWindowMode_Borderless);
  CHECK(Settings_SetLong(Settings_Find("audio_master_volume"), 40) == kSettingChange_Applied);
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "window_mode = Fullscreen"));
  CHECK(FileContains(path, "audio_master_volume = 40%"));

  CHECK(Settings_SetLong(Settings_Find("window_mode"), kWindowMode_Windowed) ==
        kSettingChange_Applied);
  CHECK(g_settings.window_mode == kWindowMode_Windowed);
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "window_mode = Fullscreen"));

  Test_SetEnv("AR_SESSION_WINDOW_MODE", "Windowed", 1);
  Settings_InitWithFile(path);
  CHECK(g_settings.window_mode == kWindowMode_Windowed);
  ClearSettingsEnv();
  Settings_InitWithFile(path);
  CHECK(g_settings.window_mode == kWindowMode_Exclusive);
  CHECK(Settings_SetLong(Settings_Find("window_mode"), kWindowMode_Windowed) ==
        kSettingChange_Applied);
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "window_mode = Windowed"));
  remove(path);
}

static void TestConfigSettingsEnvironmentPrecedence(void) {
  static const char config_path[] = "actraiser-settings-config-test.ini";
  static const char settings_path[] = "actraiser-settings-layer-test.ini";
  static const char saved_path[] = "actraiser-settings-saved-test.ini";
  remove(config_path);
  remove(settings_path);
  remove(saved_path);
  remove("actraiser-settings-saved-test.ini.tmp");

  ClearSettingsEnv();
  CHECK(WriteTextFile(config_path, "[Graphics]\n"
                                   "WindowScale = 4\n"
                                   "Fullscreen = 1\n"
                                   "ExtendedAspectRatio = 16:9\n"
                                   "AspectPAR = 4:3\n"
                                   "[Sound]\n"
                                   "AudioFreq = 32040\n"
                                   "AR_AUDIO_VOLUME = 65\n"
                                   "[Cheats]\n"
                                   "AR_DISPLAY_MODE = 2\n"
                                   "AR_WS_SPRITES = 1\n"
                                   "[KeyMap]\n"
                                   "Fullscreen = Alt+Return\n"));
  ParseConfigFile(config_path);

  CHECK(WriteTextFile(settings_path, "# menu-owned layer\n"
                                     "window_scale = 5\n"
                                     "audio_master_volume = 70%\n"
                                     "audio_music_volume = 60%\n"
                                     "audio_sfx_volume = 75%\n"
                                     "audio_extended_channels = On\n"
                                     "extended_aspect = 16:10\n"
                                     "pixel_aspect = Square pixels\n"
                                     "ws_sprites = On\n"
                                     "cheat_moonjump_speed = 9\n"
                                     "cheat_moonjump_button = $4000\n"
                                     "unknown_future_key = retained-by-future-version\n"));

  /* Real environment values must remain distinguishable from config.ini's
   * staged AR_* compatibility values and win over both file layers. */
  Test_SetEnv("AR_AUDIO_VOLUME", "85", 1);
  Test_SetEnv("AR_MUSIC_VOLUME", "55", 1);
  Test_SetEnv("AR_WS_SPRITES", "0", 1);
  DisplayGeometry_SetHorizontal(52, 52);
  Settings_InitWithFile(settings_path);
  Settings_FinalizeDisplayMode();

  CHECK(g_settings.window_scale == 5); /* settings > config */
  CHECK(g_settings.hd_mode7 && !g_settings.hd_town_filter);
  /* Legacy [Graphics] Fullscreen=1 maps to Borderless; [KeyMap] Fullscreen did
   * not clobber it. */
  CHECK(g_settings.window_mode == kWindowMode_Borderless);
  CHECK(g_settings.audio_frequency == kAudioFrequency_32040);
  CHECK(Settings_AudioFrequencyHz() == 32040);
  CHECK(g_settings.audio_master_volume == 85); /* env > settings > config */
  CHECK(g_settings.audio_music_volume == 55);
  CHECK(g_settings.audio_sfx_volume == 75);
  CHECK(g_settings.audio_extended_channels);
  CHECK(!g_settings.ws_sprites);
  CHECK(g_settings.display_mode == kDisplayMode_Custom);
  CHECK(Settings_ExtendedAspectX() == 16 && Settings_ExtendedAspectY() == 10);
  CHECK(g_settings.pixel_aspect == kPixelAspect_Square);
  CHECK(g_settings.cheat_moonjump); /* migrated from the old speed-only row */
  CHECK(g_settings.cheat_moonjump_speed == 9);

  CHECK(Settings_SetLong(Settings_Find("window_scale"), 6) == kSettingChange_Applied);
  CHECK(Settings_SetLong(Settings_Find("hd_mode7"), 0) == kSettingChange_Applied);
  CHECK(Settings_SetLong(Settings_Find("audio_master_volume"), 40) == kSettingChange_Applied);
  CHECK(Settings_SetText(Settings_Find("localization_presentation"), "Enhanced") ==
        kSettingChange_Applied);
  CHECK(Settings_SetLong(Settings_Find("localization_font_scale_percent"), 115) ==
        kSettingChange_Applied);
  CHECK(Settings_Save(saved_path));
  CHECK(FileContains(saved_path, "window_scale = 6"));
  CHECK(FileContains(saved_path, "hd_mode7 = Off"));
  CHECK(FileContains(saved_path, "audio_master_volume = 40%"));
  CHECK(FileContains(saved_path, "localization_presentation = Enhanced"));
  CHECK(FileContains(saved_path, "localization_font_scale_percent = 115"));
  CHECK(FileContains(saved_path, "audio_music_volume = 55%"));
  CHECK(FileContains(saved_path, "audio_sfx_volume = 75%"));
  CHECK(FileContains(saved_path, "audio_extended_channels = On"));
  CHECK(FileContains(saved_path, "audio_frequency = 32.04 kHz"));
  CHECK(FileContains(saved_path, "turbo_multiplier = 8"));
  CHECK(FileContains(saved_path, "cheat_moonjump = On"));
  CHECK(FileContains(saved_path, "cheat_moonjump_speed = 9"));
  CHECK(!FileContains(saved_path, "cheat_moonjump_button"));
  CHECK(!FileContains(saved_path, "ignore_aspect_ratio ="));
  CHECK(!FileContains(saved_path, "uncapped_framerate ="));
  CHECK(!FileContains(saved_path, "sim3d_picker_exit_ease ="));
  CHECK(!FileContains(saved_path, "ws_bgrefresh ="));
  CHECK(FileContains(saved_path, "warp_target = 0101"));
  CHECK(FileContains(saved_path, "save_backend = native-srm"));
  CHECK(FileContains(saved_path, "save_prog_fillmore = Leave as-is"));
  CHECK(FileContains(saved_path, "save_master_level = Leave as-is"));
  CHECK(FileContains(saved_path, "save_player_name = Leave as-is"));
  CHECK(FileContains(saved_path, "save_score_northwall_2 = Leave as-is"));
  CHECK(!FileContains(saved_path, "toggle_pause ="));
  CHECK(!FileContains(saved_path, "display_mode ="));
  CHECK(!FileContains("actraiser-settings-saved-test.ini.tmp", "anything"));
  CHECK(Settings_SetLong(Settings_Find("audio_master_volume"), 45) == kSettingChange_Applied);
  CHECK(Settings_Save(saved_path)); /* atomically replace an existing file */
  CHECK(FileContains(saved_path, "audio_master_volume = 45%"));

  ClearSettingsEnv();
  Test_SetEnv("AR_WINDOW_MODE", "Windowed", 1);
  DisplayGeometry_SetHorizontal(52, 52);
  Settings_InitWithFile(saved_path);
  Settings_FinalizeDisplayMode();
  CHECK(!g_settings.hd_mode7);
  CHECK(g_settings.window_scale == 6);
  CHECK(g_settings.window_mode == kWindowMode_Windowed);
  CHECK(g_settings.audio_master_volume == 45);
  CHECK(g_settings.localization_presentation == 1);
  CHECK(g_settings.localization_font_scale_percent == 115);
  CHECK(g_settings.audio_frequency == kAudioFrequency_32040);
  CHECK(Settings_AudioFrequencyHz() == 32040);
  CHECK(!g_settings.ws_sprites);
  CHECK(g_settings.display_mode == kDisplayMode_Custom);
  CHECK(Settings_ExtendedAspectX() == 16 && Settings_ExtendedAspectY() == 10);

  remove(config_path);
  remove(settings_path);
  remove(saved_path);
}

static void TestLegacySeedEncodings(void) {
  ClearSettingsEnv();
  Test_SetEnv("AR_INF_MP", "1", 1);
  Test_SetEnv("AR_INF_HP", "0x20", 1); /* leading zero historically disables */
  Test_SetEnv("AR_MOONJUMP", "9", 1);
  Test_SetEnv("AR_NO_KNOCKBACK", "1", 1);
  Test_SetEnv("AR_PIN", "7E00210A,7F1234AA", 1);
  Test_SetEnv("AR_WS_SPRITES", "0", 1);
  Test_SetEnv("AR_AUDIO_VOLUME", "137", 1);
  Test_SetEnv("AR_DIALOG_BLIP", "0", 1);
  Test_SetEnv("AR_TURBO_MULT", "1", 1);
  Test_SetEnv("AR_WARP", "0605", 1);
  DisplayGeometry_SetHorizontal(43, 43);
  Settings_Init();

  CHECK(g_settings.cheat_inf_mp == 10);
  CHECK(g_settings.cheat_inf_hp == 0);
  CHECK(g_settings.cheat_moonjump);
  CHECK(g_settings.cheat_moonjump_speed == 9);
  CHECK(g_settings.cheat_no_knockback == kNoKnockback_On);
  CHECK(g_settings.pin_count == 2);
  CHECK(g_settings.audio_master_volume == 100);
  CHECK(!g_settings.audio_dialog_blip);
  CHECK(g_settings.turbo_multiplier == 2);
  CHECK(g_settings.warp_target == 0x0605);
  CHECK(g_settings.pins[0].off == 0x0021 && g_settings.pins[0].val == 0x0a);
  CHECK(g_settings.pins[1].off == 0x11234 && g_settings.pins[1].val == 0xaa);
  CHECK(g_settings.display_mode == kDisplayMode_Custom);

  Test_SetEnv("AR_DISPLAY_MODE", "1", 1);
  Settings_Init();
  CHECK(g_settings.display_mode == kDisplayMode_WideRaw);
  CHECK(g_settings.ws_action && g_settings.ws_sim);
  CHECK(!g_settings.ws_sprites);
}

static void TestMutationApi(void) {
  ClearSettingsEnv();
  DisplayGeometry_SetHorizontal(43, 43);
  Settings_Init();
  Settings_SetChangeObserver(ChangeObserved);
  s_observer_calls = 0;

  const SettingDesc *sprites = Settings_Find("ws_sprites");
  CHECK(Settings_SetLong(sprites, 0) == kSettingChange_Applied);
  CHECK(!g_settings.ws_sprites);
  CHECK(g_settings.display_mode == kDisplayMode_Custom);
  CHECK(s_observer_calls == 1 && s_observer_desc == sprites);
  CHECK(Settings_SetLong(sprites, 0) == kSettingChange_Unchanged);
  CHECK(s_observer_calls == 1);
  CHECK(Settings_SetLong(sprites, 1) == kSettingChange_Applied);
  CHECK(g_settings.display_mode == kDisplayMode_WideFull);

  const SettingDesc *hud_scale = Settings_Find("hud_scale_percent");
  CHECK(Settings_SetLong(hud_scale, 287) == kSettingChange_Applied);
  CHECK(g_settings.hud_scale_percent == 275);
  char hud_value[32];
  Settings_FormatValue(hud_scale, hud_value, sizeof(hud_value));
  CHECK(!strcmp(hud_value, "2.75x"));

  const SettingDesc *menu_scale = Settings_Find("menu_scale_percent");
  CHECK(menu_scale && menu_scale->maxval == 800);
  CHECK(Settings_SetLong(menu_scale, 162) == kSettingChange_Applied);
  CHECK(g_settings.menu_scale_percent == 150);
  Settings_FormatValue(menu_scale, hud_value, sizeof(hud_value));
  CHECK(!strcmp(hud_value, "1.50x"));
  CHECK(Settings_SetText(menu_scale, "Auto") == kSettingChange_Applied);
  CHECK(g_settings.menu_scale_percent == 0);

  const SettingDesc *menu_layout = Settings_Find("settings_menu_layout");
  CHECK(g_settings.settings_menu_layout == kSettingsMenuLayout_Auto);
  CHECK(Settings_SetText(menu_layout, "Touch") == kSettingChange_Applied);
  CHECK(g_settings.settings_menu_layout == kSettingsMenuLayout_Touch);
  Settings_FormatValue(menu_layout, hud_value, sizeof(hud_value));
  CHECK(!strcmp(hud_value, "Touch"));
  CHECK(Settings_Reset(menu_layout) == kSettingChange_Applied);
  CHECK(g_settings.settings_menu_layout == kSettingsMenuLayout_Auto);

  const SettingDesc *volume = Settings_Find("audio_master_volume");
  const SettingDesc *music_volume = Settings_Find("audio_music_volume");
  const SettingDesc *sfx_volume = Settings_Find("audio_sfx_volume");
  const SettingDesc *extended_channels = Settings_Find("audio_extended_channels");
  CHECK(Settings_SetLong(volume, 87) == kSettingChange_Applied);
  CHECK(g_settings.audio_master_volume == 85);
  CHECK(s_observer_desc == volume);
  char volume_value[16];
  Settings_FormatValue(volume, volume_value, sizeof(volume_value));
  CHECK(!strcmp(volume_value, "85%"));
  CHECK(Settings_SetText(volume, "40%") == kSettingChange_Applied);
  CHECK(g_settings.audio_master_volume == 40);
  CHECK(Settings_SetLong(volume, -1) == kSettingChange_Applied);
  CHECK(g_settings.audio_master_volume == 0);
  CHECK(Settings_SetText(music_volume, "65%") == kSettingChange_Applied);
  CHECK(g_settings.audio_music_volume == 65);
  CHECK(Settings_SetLong(sfx_volume, 42) == kSettingChange_Applied);
  CHECK(g_settings.audio_sfx_volume == 40);
  CHECK(Settings_SetLong(extended_channels, 1) == kSettingChange_RestartPending);
  CHECK(g_settings.audio_extended_channels);

  const SettingDesc *dialog_blip = Settings_Find("audio_dialog_blip");
  CHECK(Settings_SetLong(dialog_blip, 0) == kSettingChange_Applied);
  CHECK(!g_settings.audio_dialog_blip);

  const SettingDesc *frequency = Settings_Find("audio_frequency");
  CHECK(Settings_SetText(frequency, "48 kHz") == kSettingChange_RestartPending);
  CHECK(g_settings.audio_frequency == kAudioFrequency_48000);
  CHECK(Settings_AudioFrequencyHz() == 48000);
  CHECK(Settings_SetText(frequency, "32000") == kSettingChange_Rejected);
  CHECK(Settings_AudioFrequencyHz() == 48000);

  const SettingDesc *music = Settings_Find("music_replacements");
  CHECK(Settings_SetLong(music, 0) == kSettingChange_Applied);
  CHECK(!g_settings.music_replacements && s_observer_desc == music);

  char value[512];
  const SettingDesc *save_backend = Settings_Find("save_backend");
  CHECK(Settings_SetText(save_backend, "ini") == kSettingChange_RestartPending);
  CHECK(g_settings.save_backend == 1);
  const SettingDesc *save_fillmore = Settings_Find("save_prog_fillmore");
  CHECK(Settings_SetText(save_fillmore, "act2-cleared") == kSettingChange_Applied);
  CHECK(g_settings.save_region_progress[0] == kSaveProgressEdit_Act2Cleared);
  Settings_FormatValue(save_fillmore, value, sizeof(value));
  CHECK(!strcmp(value, "Act 2 cleared"));
  const SettingDesc *save_level = Settings_Find("save_master_level");
  CHECK(Settings_SetText(save_level, "17") == kSettingChange_Applied);
  CHECK(g_settings.save_master_level == 17);
  Settings_FormatValue(save_level, value, sizeof(value));
  CHECK(!strcmp(value, "17"));
  const SettingDesc *save_mp = Settings_Find("save_master_mp");
  CHECK(Settings_SetText(save_mp, "0") == kSettingChange_Applied);
  CHECK(g_settings.save_master_mp == 1);
  Settings_FormatValue(save_mp, value, sizeof(value));
  CHECK(!strcmp(value, "0"));
  const SettingDesc *save_page = Settings_Find("save_editor_page");
  CHECK(Settings_SetText(save_page, "Status") == kSettingChange_Applied);
  CHECK(!Settings_IsMenuVisible(save_fillmore));
  CHECK(Settings_IsMenuVisible(save_level));
  CHECK(Settings_IsMenuVisible(Settings_Find("save_player_name")));
  const SettingDesc *save_name = Settings_Find("save_player_name");
  CHECK(Settings_SetText(save_name, "CODEX") == kSettingChange_Applied);
  CHECK(!strcmp(g_settings.save_player_name, "CODEX"));
  CHECK(Settings_SetText(save_name, "TOO-LONG-NAME") == kSettingChange_Rejected);
  const SettingDesc *save_magic = Settings_Find("save_magic_slot_1");
  CHECK(Settings_SetLong(save_page, kSaveEditorPage_Magic) == kSettingChange_Applied);
  CHECK(Settings_IsMenuVisible(save_magic));
  CHECK(!Settings_IsMenuVisible(save_level));
  CHECK(Settings_SetText(save_magic, "Magical Aura") == kSettingChange_Applied);
  CHECK(g_settings.save_magic_slots[0] == 4);
  const SettingDesc *save_equipped = Settings_Find("save_equipped_magic");
  CHECK(Settings_SetText(save_equipped, "Magical Stardust") == kSettingChange_Applied);
  CHECK(g_settings.save_equipped_magic == 3);
  const SettingDesc *save_item = Settings_Find("save_item_slot_8");
  CHECK(Settings_SetLong(save_page, kSaveEditorPage_Items) == kSettingChange_Applied);
  CHECK(Settings_IsMenuVisible(save_item));
  CHECK(Settings_SetText(save_item, "Strength of Angel") == kSettingChange_Applied);
  CHECK(g_settings.save_item_slots[7] == 14);
  const SettingDesc *save_score = Settings_Find("save_score_northwall_2");
  CHECK(Settings_SetLong(save_page, kSaveEditorPage_Scores) == kSettingChange_Applied);
  CHECK(Settings_IsMenuVisible(save_score));
  CHECK(Settings_SetText(save_score, "12340") == kSettingChange_Applied);
  CHECK(g_settings.save_scores[5][1] == 1235);
  Settings_FormatValue(save_score, value, sizeof(value));
  CHECK(!strcmp(value, "12340"));
  CHECK(Settings_SetText(save_score, "12345") == kSettingChange_Rejected);

  const SettingDesc *turbo = Settings_Find("turbo_multiplier");
  CHECK(Settings_SetLong(turbo, 12) == kSettingChange_Applied);
  CHECK(g_settings.turbo_multiplier == 12);
  const SettingDesc *warp = Settings_Find("warp_target");
  CHECK(Settings_SetText(warp, "0303") == kSettingChange_Applied);
  CHECK(g_settings.warp_target == 0x0303);
  Settings_FormatValue(warp, value, sizeof(value));
  CHECK(!strcmp(value, "0303"));
  CHECK(Settings_SetText(warp, "garbage") == kSettingChange_Rejected);
  CHECK(g_settings.warp_target == 0x0303);

  /* The renderer choice is gone: the PPU has one path, so there was nothing
   * left to select between and the key must no longer resolve. */
  CHECK(Settings_Find("new_renderer") == NULL);
  const SettingDesc *aspect = Settings_Find("extended_aspect");
  CHECK(Settings_IsMenuVisible(aspect));
  CHECK(aspect->enum_count == kScreenAspect_Count);
  CHECK(aspect->maxval == kScreenAspect_Auto);
  CHECK(!strcmp(aspect->enum_labels[kScreenAspect_Auto], "Auto"));
  CHECK(Settings_SetText(aspect, "16:9") == kSettingChange_Applied);
  Settings_FormatValue(aspect, value, sizeof(value));
  CHECK(!strcmp(value, "16:9"));
  CHECK(Settings_SetText(aspect, "21:9") == kSettingChange_Rejected);
  CHECK(Settings_SetText(aspect, "Auto") == kSettingChange_Applied);
  CHECK(g_settings.extended_aspect == kScreenAspect_Auto);
  CHECK(!Settings_IgnoreAspectRatio() && !g_settings.ignore_aspect_ratio);
  Settings_FormatValue(aspect, value, sizeof(value));
  CHECK(!strcmp(value, "Auto"));
  CHECK(Settings_SetText(aspect, "auto") == kSettingChange_Unchanged);
  CHECK(Settings_SetText(aspect, "4") == kSettingChange_Unchanged);
  CHECK(Settings_SetText(aspect, "16:9") == kSettingChange_Applied);
  const SettingDesc *pixel_aspect = Settings_Find("pixel_aspect");
  CHECK(Settings_SetText(pixel_aspect, "Square pixels") == kSettingChange_Applied);
  const SettingDesc *window_scale = Settings_Find("window_scale");
  CHECK(Settings_SetLong(window_scale, 4) == kSettingChange_Applied);
  CHECK(g_settings.window_scale == 4);

  const SettingDesc *mp = Settings_Find("cheat_inf_mp");
  CHECK(Settings_SetLong(mp, 1) == kSettingChange_Applied);
  Settings_FormatValue(mp, value, sizeof(value));
  CHECK(!strcmp(value, "1"));
  CHECK(Settings_SetText(mp, value) == kSettingChange_Unchanged);
  CHECK(Settings_SetLong(mp, 999) == kSettingChange_Applied);
  CHECK(g_settings.cheat_inf_mp == 255);
  Settings_FormatValue(mp, value, sizeof(value));
  CHECK(!strcmp(value, "255"));

  const SettingDesc *no_knockback = Settings_Find("cheat_no_knockback");
  CHECK(no_knockback->type == kSettingType_Enum);
  CHECK(Settings_SetLong(no_knockback, 1) == kSettingChange_Applied);
  Settings_FormatValue(no_knockback, value, sizeof(value));
  CHECK(!strcmp(value, "On"));
  CHECK(Settings_SetText(no_knockback, value) == kSettingChange_Unchanged);
  CHECK(Settings_SetText(no_knockback, "true") == kSettingChange_Unchanged);
  CHECK(Settings_SetText(no_knockback, "2") == kSettingChange_Applied);
  CHECK(g_settings.cheat_no_knockback == kNoKnockback_Retro);
  Settings_FormatValue(no_knockback, value, sizeof(value));
  CHECK(!strcmp(value, "Retro"));
  CHECK(Settings_SetText(no_knockback, value) == kSettingChange_Unchanged);
  CHECK(Settings_SetText(no_knockback, "3") == kSettingChange_Rejected);
  CHECK(Settings_SetText(no_knockback, "Off") == kSettingChange_Applied);
  CHECK(g_settings.cheat_no_knockback == kNoKnockback_Off);

  const SettingDesc *freeze = Settings_Find("cheat_freeze_timer");
  Settings_FormatValue(freeze, value, sizeof(value));
  CHECK(!strcmp(value, "Off"));
  CHECK(Settings_SetText(freeze, value) == kSettingChange_Unchanged);

  const SettingDesc *magic = Settings_Find("cheat_all_magic");
  CHECK(Settings_SetLong(magic, 1) == kSettingChange_Applied);
  CHECK(Settings_SetLong(magic, 0) == kSettingChange_AppliedStickyDisable);
  CHECK(s_observer_result == kSettingChange_AppliedStickyDisable);

  const SettingDesc *pins = Settings_Find("pins");
  CHECK(Settings_SetText(pins, "7E00210A,7F1234AA") == kSettingChange_Applied);
  Settings_FormatValue(pins, value, sizeof(value));
  CHECK(!strcmp(value, "7E00210A,7F1234AA"));
  CHECK(Settings_Reset(pins) == kSettingChange_AppliedStickyDisable);
  CHECK(g_settings.pin_count == 0);

  const SettingDesc *display = Settings_Find("display_mode");
  CHECK(Settings_SetText(display, "Widescreen raw") == kSettingChange_Applied);
  CHECK(g_settings.display_mode == kDisplayMode_WideRaw);
  CHECK(g_settings.ws_action && !g_settings.ws_sprites);
  CHECK(Settings_Reset(display) == kSettingChange_Applied);
  CHECK(g_settings.display_mode == kDisplayMode_WideFull);
  CHECK(g_settings.ws_action && g_settings.ws_sprites);
}

static void TestDisplayModeCycle(void) {
  const char *path = "actraiser-display-mode-cycle-test.ini";
  ClearSettingsEnv();
  Settings_ClearConfigLayer();
  DisplayGeometry_SetHorizontal(43, 43);
  Settings_Init();
  Settings_FinalizeDisplayMode();
  const SettingDesc *display = Settings_Find("display_mode");
  const SettingDesc *debug = Settings_Find("show_debug_settings");
  CHECK(!Settings_ValueAvailable(display, kDisplayMode_WideRaw));
  CHECK(Settings_IsMenuVisible(display));
  Settings_SetDisplayMode(kDisplayMode_43);
  CHECK(Settings_CycleDisplayMode() == kDisplayMode_WideFull);
  CHECK(g_settings.ws_action && g_settings.ws_sprites);
  CHECK(Settings_CycleDisplayMode() == kDisplayMode_43);

  CHECK(Settings_SetLong(debug, 1) == kSettingChange_Applied);
  CHECK(Settings_ValueAvailable(display, kDisplayMode_WideRaw));
  CHECK(Settings_CycleDisplayMode() == kDisplayMode_WideRaw);
  CHECK(g_settings.ws_action && !g_settings.ws_sprites);
  CHECK(Settings_CycleDisplayMode() == kDisplayMode_WideFull);
  CHECK(Settings_CycleDisplayMode() == kDisplayMode_43);
  CHECK(Settings_CycleDisplayMode() == kDisplayMode_WideRaw);

  /* Hiding the choice leaves a previously selected profile intact. */
  CHECK(Settings_SetLong(debug, 0) == kSettingChange_Applied);
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "display_mode = Widescreen raw"));
  Settings_InitWithFile(path);
  Settings_FinalizeDisplayMode();
  CHECK(g_settings.display_mode == kDisplayMode_WideRaw);
  CHECK(!Settings_ValueAvailable(display, kDisplayMode_WideRaw));
  CHECK(Settings_CycleDisplayMode() == kDisplayMode_WideFull);
  CHECK(Settings_CycleDisplayMode() == kDisplayMode_43);
  CHECK(Settings_CycleDisplayMode() == kDisplayMode_WideFull);
  remove(path);
}

static void TestCategoryReset(void) {
  ClearSettingsEnv();
  DisplayGeometry_SetHorizontal(43, 43);
  Settings_Init();
  Settings_SetChangeObserver(NULL);

  const SettingDesc *sim_mode = Settings_Find("sim3d_mode");

  const SettingDesc *sim_tilt = Settings_Find("sim3d_tilt_x_mrad");
  const SettingDesc *volume = Settings_Find("audio_master_volume");
  const SettingDesc *frequency = Settings_Find("audio_frequency");
  CHECK(sim_mode && sim_tilt && volume && frequency);
  CHECK(Settings_SetLong(sim_mode, 1) == kSettingChange_Applied);
  CHECK(Settings_SetLong(sim_tilt, sim_tilt->defval - sim_tilt->step) == kSettingChange_Applied);
  CHECK(Settings_SetLong(volume, 55) == kSettingChange_Applied);
  CHECK(Settings_SetLong(frequency, kAudioFrequency_48000) == kSettingChange_RestartPending);

  /* A registry category is narrow: resetting Town camera must not reset the
   * Town scene master toggle or an unrelated Audio setting. */
  CHECK(Settings_ResetCategory(kSettingCat_SimCamera) == kSettingChange_Applied);
  CHECK(g_settings.sim3d_tilt_x_mrad == sim_tilt->defval);
  CHECK(g_settings.sim3d_mode);
  CHECK(g_settings.audio_master_volume == 55);
  CHECK(g_settings.audio_frequency == kAudioFrequency_48000);
  CHECK(Settings_ResetCategory(kSettingCat_SimCamera) == kSettingChange_Unchanged);

  /* Batch results preserve the strongest consequence from any row. */
  CHECK(Settings_ResetCategory(kSettingCat_Audio) == kSettingChange_RestartPending);
  CHECK(g_settings.audio_master_volume == volume->defval);
  CHECK(g_settings.audio_frequency == frequency->defval);
  CHECK(g_settings.sim3d_mode);
  CHECK(Settings_ResetCategory(kSettingCat_Count) == kSettingChange_Rejected);
}

static void TestCheatsCanBeStagedOutsideTheirRuntimeMode(void) {
  ClearSettingsEnv();
  memset(g_ram, 0, sizeof(g_ram));
  DisplayGeometry_SetHorizontal(43, 43);
  Settings_Init();

  /* $18=00 is the simulation/title/UI family. Action-only effects must remain
   * editable here; the runtime action gate consumes them after transition. */
  CHECK(g_ram[0x18] == 0);
  const SettingDesc *hp = Settings_Find("cheat_inf_hp");
  const SettingDesc *freeze = Settings_Find("cheat_freeze_timer");
  const SettingDesc *moonjump = Settings_Find("cheat_moonjump");
  const SettingDesc *moonjump_speed = Settings_Find("cheat_moonjump_speed");
  const SettingDesc *no_knockback = Settings_Find("cheat_no_knockback");
  CHECK(Settings_IsAvailable(hp));
  CHECK(Settings_IsAvailable(freeze));
  CHECK(Settings_IsAvailable(moonjump));
  CHECK(Settings_IsAvailable(moonjump_speed));
  CHECK(Settings_Find("cheat_moonjump_button") == NULL);
  CHECK(Settings_IsAvailable(no_knockback));
  CHECK(Settings_SetLong(hp, 32) == kSettingChange_Applied);
  CHECK(Settings_SetLong(freeze, 1) == kSettingChange_Applied);
  CHECK(Settings_SetLong(moonjump, 1) == kSettingChange_Applied);
  CHECK(Settings_SetLong(moonjump_speed, 9) == kSettingChange_Applied);
  CHECK(Settings_SetLong(no_knockback, 1) == kSettingChange_Applied);

  g_ram[0x18] = 1;
  CHECK(g_settings.cheat_inf_hp == 32);
  CHECK(g_settings.cheat_freeze_timer);
  CHECK(g_settings.cheat_moonjump);
  CHECK(g_settings.cheat_moonjump_speed == 9);
  CHECK(g_settings.cheat_no_knockback == kNoKnockback_On);
}

static void TestNoWideBudget(void) {
  ClearSettingsEnv();
  Test_SetEnv("AR_DISPLAY_MODE", "2", 1);
  DisplayGeometry_SetHorizontal(0, 0);
  Settings_Init();
  CHECK(g_settings.display_mode == kDisplayMode_43);
  CHECK(Settings_SetLong(Settings_Find("display_mode"), kDisplayMode_WideRaw) ==
        kSettingChange_Unchanged);
  CHECK(Settings_VisibleX0() == 0);
  CHECK(Settings_VisibleWidth() == 256);
}

/* Input bindings: defaults reproduce the pre-rebinding hard-coded keyboard
 * layout, every row survives the ini text round trip, and claiming a control
 * that another row already owns steals it rather than double-binding. */
static void TestInputBindingHints(void) {
  Settings_Init();
  CHECK(!InputMap_KeyRequiresHandoff(SDL_SCANCODE_Z));
  CHECK(InputMap_KeyRequiresHandoff(SDL_SCANCODE_M));
  CHECK(InputMap_KeyRequiresHandoff(SDL_SCANCODE_S));
  g_settings.input_bind[kInputClass_Keyboard][kInputAction_CamYawLeft] =
      INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_Z, false);
  CHECK(!InputMap_KeyRequiresHandoff(SDL_SCANCODE_Z));
  g_settings.input_bind[kInputClass_Keyboard][kInputAction_Menu] =
      INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_Z, false);
  CHECK(InputMap_KeyRequiresHandoff(SDL_SCANCODE_Z));
  Settings_Init();
  char hint[64];
  const uint32 north = INPUT_BIND_MAKE(kInputBind_PadButton, SDL_GAMEPAD_BUTTON_NORTH, false);
  InputMap_FormatBindingHint(hint, sizeof(hint), north, SDL_GAMEPAD_TYPE_XBOXONE);
  CHECK(!strcmp(hint, "Y"));
  InputMap_FormatBindingHint(hint, sizeof(hint), north, SDL_GAMEPAD_TYPE_PS5);
  CHECK(!strcmp(hint, "Triangle"));
  InputMap_FormatBindingHint(hint, sizeof(hint), north, SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO);
  CHECK(!strcmp(hint, "X"));
  InputMap_FormatBindingHint(hint, sizeof(hint),
                             INPUT_BIND_MAKE(kInputBind_PadButton, SDL_GAMEPAD_BUTTON_WEST, false),
                             SDL_GAMEPAD_TYPE_PS4);
  CHECK(!strcmp(hint, "Square"));
  const uint32 shoulder =
      INPUT_BIND_MAKE(kInputBind_PadButton, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, false);
  InputMap_FormatBindingHint(hint, sizeof(hint), shoulder, SDL_GAMEPAD_TYPE_XBOXONE);
  CHECK(!strcmp(hint, "LB"));
  InputMap_FormatBindingHint(hint, sizeof(hint), shoulder, SDL_GAMEPAD_TYPE_PS5);
  CHECK(!strcmp(hint, "L1"));
  InputMap_FormatBindingHint(hint, sizeof(hint), shoulder, SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO);
  CHECK(!strcmp(hint, "L"));
  CHECK(InputMap_ActionHintForDevice(hint, sizeof(hint), kInputAction_B, kInputClass_Keyboard));
  CHECK(!strcmp(hint, "Z"));
  CHECK(InputMap_ActionHintForDevice(hint, sizeof(hint), kInputAction_B, kInputClass_Gamepad));
  CHECK(!strcmp(hint, "A"));
  CHECK(
      !InputMap_ActionHintForDevice(hint, sizeof(hint), kInputAction_Count, kInputClass_Keyboard));
  CHECK(!*hint);
  CHECK(!InputMap_ActionHintForDevice(hint, sizeof(hint), kInputAction_B, -1));
  CHECK(!*hint);
  InputMap_FormatBindingHint(hint, sizeof(hint), 0, SDL_GAMEPAD_TYPE_STANDARD);
  CHECK(!hint[0]);
  InputMap_FormatBindingHint(hint, sizeof(hint),
                             INPUT_BIND_MAKE(kInputBind_PadAxis, SDL_GAMEPAD_AXIS_RIGHTX, true),
                             SDL_GAMEPAD_TYPE_STANDARD);
  CHECK(!strcmp(hint, "RS Left"));
  /* Forced gamepad mode retains the same disconnected-pad keyboard safety
   * valve as gameplay; the hint follows a remap and disappears when unbound. */
  g_settings.input_device = kInputDevice_Gamepad;
  InputMap_GameActionHint(hint, sizeof(hint), kInputAction_SimDescribe);
  CHECK(!strcmp(hint, "S"));
  g_settings.input_bind[kInputClass_Keyboard][kInputAction_SimDescribe] =
      INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_F1, false);
  InputMap_GameActionHint(hint, sizeof(hint), kInputAction_SimDescribe);
  CHECK(!strcmp(hint, "F1"));
  g_settings.input_bind[kInputClass_Keyboard][kInputAction_SimDescribe] = 0;
  InputMap_GameActionHint(hint, sizeof(hint), kInputAction_SimDescribe);
  CHECK(!hint[0]);
}

static void TestButtonPrompts(void) {
  Settings_Init();
  InputMap_Clear();
  const SettingDesc *mode=Settings_Find("localization_button_prompts");
  CHECK(mode && g_settings.localization_button_prompts==0);
  CHECK(Settings_SetText(mode,"Button glyphs")==kSettingChange_Applied);
  CHECK(g_settings.localization_button_prompts==1);
  CHECK(Settings_SetText(mode,"Text")==kSettingChange_Applied);
  CHECK(g_settings.localization_button_prompts==0);
  const uint32 south=INPUT_BIND_MAKE(kInputBind_PadButton,SDL_GAMEPAD_BUTTON_SOUTH,false);
  const uint32 north=INPUT_BIND_MAKE(kInputBind_PadButton,SDL_GAMEPAD_BUTTON_NORTH,false);
  ArButtonPrompt prompt;
  InputMap_FormatButtonPrompt(&prompt,south,SDL_GAMEPAD_TYPE_XBOXONE);
  CHECK(!strcmp(prompt.label,"A") && !strcmp(prompt.icon,"button.glyph.xbox.a"));
  InputMap_FormatButtonPrompt(&prompt,south,SDL_GAMEPAD_TYPE_PS5);
  CHECK(!strcmp(prompt.label,"Cross") && !strcmp(prompt.icon,"button.glyph.playstation.cross"));
  InputMap_FormatButtonPrompt(&prompt,north,SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO);
  CHECK(!strcmp(prompt.label,"X") && !strcmp(prompt.icon,"button.glyph.nintendo.x"));
  InputMap_FormatButtonPrompt(
      &prompt, INPUT_BIND_MAKE(kInputBind_PadAxis, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, false),
      SDL_GAMEPAD_TYPE_PS4);
  CHECK(!strcmp(prompt.icon,"button.glyph.playstation.l2"));
  InputMap_FormatButtonPrompt(
      &prompt, INPUT_BIND_MAKE(kInputBind_PadAxis, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, false),
      SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO);
  CHECK(!strcmp(prompt.icon,"button.glyph.nintendo.zr"));
  InputMap_FormatButtonPrompt(&prompt, INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_F1, false),
                              SDL_GAMEPAD_TYPE_STANDARD);
  CHECK(!strcmp(prompt.label,"F1") && !strcmp(prompt.icon,"text:F1"));
  InputMap_FormatButtonPrompt(&prompt,0,SDL_GAMEPAD_TYPE_STANDARD);
  CHECK(!strcmp(prompt.icon,"text:—"));
  ArButtonPrompts prompts;
  g_settings.input_device=kInputDevice_Keyboard;
  g_settings.input_bind[kInputClass_Keyboard][kInputAction_B] =
      INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_F2, false);
  InputMap_CaptureButtonPrompts(NULL,&prompts);
  CHECK(!strcmp(prompts.buttons[kInputAction_B].label,"F2"));
  CHECK(!strcmp(prompts.buttons[kInputAction_B].icon,"text:F2"));
  CHECK(!strcmp(prompts.buttons[12].label,"S"));
  for (unsigned i = 0; i < kArButtonPromptCount; ++i)
    CHECK(prompts.buttons[i].label[0] && prompts.buttons[i].icon[0]);
  Settings_Init();
  InputMap_Clear();
}

static void TestRumbleEvents(void) {
  uint8_t *ram = calloc(1, kActRaiserWramSize);
  CHECK(ram != NULL);
  if (!ram) return;
  const int player = kActRaiserWram_PlayerObject;
  const int enemy = player + kActRaiserActionObjectStride;
  const int beam = enemy + kActRaiserActionObjectStride;
  ram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_Fillmore;
  ram[kActRaiserWram_CurrentMap] = 1;
  ram[kActRaiserWram_PlayerHp] = 10;
  ram[kActRaiserWram_PlayerHandler] = kActRaiserPlayerHandler_GroundControl & 255;
  ram[kActRaiserWram_PlayerHandler + 1] = kActRaiserPlayerHandler_GroundControl >> 8;
  ram[kActRaiserWram_PlayerPositionX] = 100;
  ram[enemy + kActRaiserActionObject_WorldX] = 115;
  ram[enemy + kActRaiserActionObject_HitPoints] = 4;

  /* Broad-phase overlap is not a hit. Neither is damage from a beam or spell,
   * even when the same target was under the sword earlier in this tick. */
  ActRaiserRumble_Begin(ram);
  ActRaiserRumble_AttackTest(enemy, player);
  CHECK(ActRaiserRumble_End().cue == kRumble_None);
  ActRaiserRumble_Begin(ram);
  ActRaiserRumble_AttackTest(enemy, player);
  ActRaiserRumble_AttackTest(enemy, beam);
  ram[enemy + kActRaiserActionObject_Flags] = 8;
  ram[enemy + kActRaiserActionObject_HitPoints]--;
  CHECK(ActRaiserRumble_End().cue == kRumble_None);
  ram[enemy + kActRaiserActionObject_Flags] = 0;
  ActRaiserRumble_Begin(ram);
  ActRaiserRumble_AttackTest(enemy, player);
  ram[enemy + kActRaiserActionObject_Flags] = 8;
  ram[enemy + kActRaiserActionObject_HitPoints]--;
  RumbleImpact hit = ActRaiserRumble_End();
  CHECK(hit.cue == kRumble_Strike && hit.side == 1);
  ram[enemy + kActRaiserActionObject_Flags] = 0;
  ActRaiserRumble_Begin(ram);
  ActRaiserRumble_AttackTest(enemy, player);
  ram[enemy + kActRaiserActionObject_Flags] = 8;
  ram[enemy + kActRaiserActionObject_HitPoints] = 0;
  ActRaiserRumble_AttackTest(beam, player);
  CHECK(ActRaiserRumble_End().cue == kRumble_Defeat);

  ram[enemy + kActRaiserActionObject_WorldX] = 90;
  ActRaiserRumble_Begin(ram);
  ActRaiserRumble_Contact(enemy, player);
  ram[kActRaiserWram_PlayerHp] -= 3;
  hit = ActRaiserRumble_End();
  CHECK(hit.cue == kRumble_HeavyHurt && hit.side == -1);
  ActRaiserRumble_Begin(ram);
  ram[kActRaiserWram_PlayerHp]--;
  hit = ActRaiserRumble_End();
  CHECK(hit.cue == kRumble_Hurt && !hit.side); /* terrain */
  ActRaiserRumble_Begin(ram);
  ram[kActRaiserWram_MagicCastState] = 1; /* blocked cast */
  CHECK(ActRaiserRumble_End().cue == kRumble_None);
  ram[kActRaiserWram_MagicCastState] = 0;
  ActRaiserRumble_Begin(ram);
  ram[kActRaiserWram_MagicCastTransition] = 1;
  CHECK(ActRaiserRumble_End().cue == kRumble_Cast);
  ActRaiserRumble_Begin(ram);
  CHECK(ActRaiserRumble_End().cue == kRumble_None);
  ActRaiserRumble_Begin(ram);
  ram[kActRaiserWram_PlayerHp] = 0;
  ram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_NonAction;
  ram[kActRaiserWram_CurrentMap] = kActRaiserNonActionMap_Fillmore;
  CHECK(ActRaiserRumble_End().cue == kRumble_None);

  ActRaiserRumble_Begin(ram);
  ActRaiserRumble_Arrow();
  CHECK(ActRaiserRumble_End().cue == kRumble_Arrow);
  ActRaiserRumble_Begin(ram);
  CHECK(ActRaiserRumble_End().cue == kRumble_None);
  ActRaiserRumble_Begin(ram);
  ram[kActRaiserWram_SimUserMiracleActive] = 1;
  ram[kActRaiserWram_SimMiracleKind] = 4;
  CHECK(ActRaiserRumble_End().cue == kRumble_Quake);
  ActRaiserRumble_Begin(ram);
  CHECK(ActRaiserRumble_End().cue == kRumble_None);
  ram[kActRaiserWram_AngelCurrentHp] = 4;
  ActRaiserRumble_Begin(ram);
  ActRaiserRumble_Arrow();
  ram[kActRaiserWram_AngelCurrentHp]--;
  hit = ActRaiserRumble_End();
  CHECK(hit.cue == kRumble_Hurt && !hit.side);
  free(ram);
}

typedef struct { Uint16 low, high, left, right; } TestMotors;

static bool SDLCALL TestBodyRumble(void *data, Uint16 low, Uint16 high) {
  TestMotors *motors = data;
  motors->low = low;
  motors->high = high;
  return true;
}

static bool SDLCALL TestTriggerRumble(void *data, Uint16 left, Uint16 right) {
  TestMotors *motors = data;
  motors->left = left;
  motors->right = right;
  return true;
}

static void TestRumbleOutput(void) {
  Settings_Init();
  CHECK(g_settings.input_rumble && g_settings.input_rumble_strength == 70);
  const SettingDesc *enabled = Settings_Find("input_rumble");
  const SettingDesc *strength = Settings_Find("input_rumble_strength");
  CHECK(Settings_SetLong(enabled, 0) == kSettingChange_Applied && !Settings_IsAvailable(strength));
  CHECK(Settings_SetLong(strength, 50) == kSettingChange_Applied);
  CHECK(Settings_Save("actraiser-rumble-test.ini"));
  Settings_InitWithFile("actraiser-rumble-test.ini");
  remove("actraiser-rumble-test.ini");
  CHECK(!g_settings.input_rumble && g_settings.input_rumble_strength == 50);
  CHECK(Settings_SetLong(enabled, 1) == kSettingChange_Applied && Settings_IsAvailable(strength));
  CHECK(SDL_InitSubSystem(SDL_INIT_GAMEPAD));
  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  desc.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1;
  desc.name = "Virtual rumble pad";
  TestMotors motors[2] = {0};
  SDL_JoystickID ids[2];
  for (int i = 0; i < 2; ++i) {
    desc.userdata = &motors[i];
    desc.Rumble = TestBodyRumble;
    desc.RumbleTriggers = i ? NULL : TestTriggerRumble;
    ids[i] = SDL_AttachVirtualJoystick(&desc);
    CHECK(ids[i]);
    SDL_Event added = {.type = SDL_EVENT_GAMEPAD_ADDED};
    added.gdevice.which = ids[i];
    InputMap_HandleEvent(&added);
  }
  const RumbleImpact right = {kRumble_Hurt, 1}, left = {kRumble_Hurt, -1};
  const RumbleImpact shot = {kRumble_Arrow, 0}, idle = {0};
  const Uint64 now = SDL_GetTicks();
  g_settings.input_device = kInputDevice_Auto;
  CHECK(!InputMap_UpdateRumble(true, right, now));
  InputMap_HandlePadButton(SDL_GAMEPAD_BUTTON_WEST, true);
  InputMap_HandlePadButton(SDL_GAMEPAD_BUTTON_WEST, false);

  // A release starts at the triggers, overlaps both pairs, then reaches the grips.
  CHECK(InputMap_UpdateRumble(true, shot, now));
  const int trigger = motors[0].left;
  CHECK(trigger > 0 && motors[0].right == trigger && !motors[0].low && !motors[0].high);
  CHECK(InputMap_UpdateRumble(true, idle, now + 23));
  CHECK(motors[0].left == trigger && !motors[0].high);
  CHECK(InputMap_UpdateRumble(true, idle, now + 24));
  CHECK(motors[0].left > 0 && motors[0].left < trigger && motors[0].right == motors[0].left);
  CHECK(motors[0].low > 0 && motors[0].high > motors[0].low);
  const int overlap = motors[0].high;
  CHECK(InputMap_UpdateRumble(true, idle, now + 48));
  CHECK(!motors[0].left && !motors[0].right && motors[0].high > overlap);
  const int grip = motors[0].high;

  // A second shot restarts the release. Damage immediately replaces it.
  CHECK(InputMap_UpdateRumble(true, shot, now + 60));
  CHECK(motors[0].left == trigger && !motors[0].high);
  CHECK(InputMap_UpdateRumble(true, right, now + 61));
  CHECK(motors[0].low && motors[0].right > motors[0].left);
  const int half = motors[0].low;
  CHECK(InputMap_UpdateRumble(true, (RumbleImpact){kRumble_Strike, -1}, now + 62));
  CHECK(InputMap_UpdateRumble(true, idle, now + 93));
  CHECK(motors[0].low == half && motors[0].right > motors[0].left);
  CHECK(!InputMap_UpdateRumble(false, left, now + 94));
  CHECK(!motors[0].low && !motors[0].right);
  // Town damage uses the same impact with equal trigger levels on both sides.
  CHECK(InputMap_UpdateRumble(true, shot, now + 95));
  CHECK(InputMap_UpdateRumble(true, (RumbleImpact){kRumble_Hurt, 0}, now + 96));
  CHECK(motors[0].low == half && motors[0].left && motors[0].left == motors[0].right);
  CHECK(!InputMap_UpdateRumble(false, idle, now + 97));
  g_settings.input_rumble_strength = 100;
  CHECK(InputMap_UpdateRumble(true, shot, now + 100));
  CHECK(abs(motors[0].left - trigger * 2) <= 1);
  // A late update 120 ms after release still reaches the extended grip phase.
  CHECK(InputMap_UpdateRumble(true, idle, now + 220));
  CHECK(abs(motors[0].high - grip * 2) <= 1 && !motors[0].left);
  CHECK(InputMap_UpdateRumble(true, left, now + 221));
  CHECK(motors[0].left > motors[0].right && abs(motors[0].low - half * 2) <= 1);
  g_settings.input_device = kInputDevice_Gamepad;
  g_settings.input_gamepad_slot = 2;
  // Grip-only pads respond immediately.
  CHECK(InputMap_UpdateRumble(true, shot, now + 222));
  CHECK(!motors[0].low && !motors[0].left && motors[1].low && !motors[1].right);
  CHECK(abs(motors[1].high - grip * 2) <= 1);
  g_settings.input_rumble = false;
  CHECK(!InputMap_UpdateRumble(true, left, now + 223) && !motors[1].low);
  g_settings.input_rumble = true;
  g_settings.input_device = kInputDevice_Keyboard;
  CHECK(!InputMap_UpdateRumble(true, left, now + 224) && !motors[1].low);
  InputMap_Shutdown();
  for (int i = 0; i < 2; ++i) SDL_DetachVirtualJoystick(ids[i]);
  SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
  Settings_Init();
}

static void TestInputHintDeviceRetention(void) {
  Settings_Init();
  InputMap_Clear();
  const bool initialized = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
  CHECK(initialized);
  if (!initialized) return;
  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  desc.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1;
  desc.name = "Describe hint test";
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
  /* Gameplay and polled camera input are safe; edge callbacks need ownership. */
  event.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
  event.gaxis.which = id;
  event.gaxis.axis = SDL_GAMEPAD_AXIS_LEFTX;
  event.gaxis.value = 25000;
  CHECK(InputMap_TryHandleStreamEvent(&event));
  CHECK(InputMap_State() & (1u << kInputAction_Right));
  event.gaxis.value = 0;
  CHECK(InputMap_TryHandleStreamEvent(&event));
  CHECK(!(InputMap_State() & (1u << kInputAction_Right)));
  event.gaxis.axis = SDL_GAMEPAD_AXIS_RIGHTX;
  event.gaxis.value = 10;
  CHECK(InputMap_TryHandleStreamEvent(&event));
  event.gaxis.value = 25000;
  CHECK(InputMap_TryHandleStreamEvent(&event));
  CHECK(InputMap_AnalogAction(kInputAction_CamYawRight) > 0);
  g_settings.input_bind[kInputClass_Gamepad][kInputAction_Pause] =
      INPUT_BIND_MAKE(kInputBind_PadAxis, SDL_GAMEPAD_AXIS_RIGHTX, false);
  CHECK(!InputMap_TryHandleStreamEvent(&event));
  event.gaxis.value = 0;
  CHECK(!InputMap_TryHandleStreamEvent(&event));
  g_settings.input_bind[kInputClass_Gamepad][kInputAction_Pause] = 0;
  event.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
  event.gbutton.which = id;
  event.gbutton.button = SDL_GAMEPAD_BUTTON_LEFT_STICK;
  CHECK(!InputMap_TryHandleStreamEvent(&event));
  InputMap_Clear();
  char hint[64];
  event.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
  event.gbutton.which = id;
  event.gbutton.button = SDL_GAMEPAD_BUTTON_NORTH;
  InputMap_HandleEvent(&event);
  InputMap_GameActionHint(hint, sizeof(hint), kInputAction_SimDescribe);
  CHECK(!strcmp(hint, "Y"));
  event.type = SDL_EVENT_GAMEPAD_BUTTON_UP;
  InputMap_HandleEvent(&event);
  InputMap_GameActionHint(hint, sizeof(hint), kInputAction_SimDescribe);
  CHECK(!strcmp(hint, "Y")); /* Release must not flash the keyboard hint. */
  InputMap_HandleKey(SDL_SCANCODE_UP, true, false);
  InputMap_GameActionHint(hint, sizeof(hint), kInputAction_SimDescribe);
  CHECK(!strcmp(hint, "S"));
  InputMap_HandleKey(SDL_SCANCODE_UP, false, false);
  InputMap_GameActionHint(hint, sizeof(hint), kInputAction_SimDescribe);
  CHECK(!strcmp(hint, "S"));
  g_settings.input_device = kInputDevice_Gamepad;
  g_settings.input_bind[kInputClass_Gamepad][kInputAction_SimDescribe] =
      INPUT_BIND_MAKE(kInputBind_PadButton, SDL_GAMEPAD_BUTTON_WEST, false);
  InputMap_GameActionHint(hint, sizeof(hint), kInputAction_SimDescribe);
  CHECK(!strcmp(hint, "X"));
  g_settings.input_device = kInputDevice_Keyboard;
  InputMap_GameActionHint(hint, sizeof(hint), kInputAction_SimDescribe);
  CHECK(!strcmp(hint, "S"));
  g_settings.input_device = kInputDevice_Gamepad;
  event.type = SDL_EVENT_GAMEPAD_REMOVED;
  event.gdevice.which = id;
  InputMap_HandleEvent(&event);
  InputMap_GameActionHint(hint, sizeof(hint), kInputAction_SimDescribe);
  CHECK(!strcmp(hint, "S"));
  InputMap_Shutdown();
  SDL_DetachVirtualJoystick(id);
  SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

static void TestTwinStickBindings(void) {
  Settings_Init();
  InputMap_Clear();
  g_settings.input_device = kInputDevice_Keyboard;
  /* Explicit opt-in: no shoot row has a default on either device. */
  for (int a = kInputAction_ShootUp; a <= kInputAction_ShootLeft; ++a)
    CHECK(!g_settings.input_bind[kInputClass_Keyboard][a] &&
          !g_settings.input_bind[kInputClass_Gamepad][a]);
  const SettingDesc *key_up = Settings_Find("bind_key_shoot_up");
  const SettingDesc *key_down = Settings_Find("bind_key_shoot_down");
  const SettingDesc *key_left = Settings_Find("bind_key_shoot_left");
  const SettingDesc *pad_left = Settings_Find("bind_pad_shoot_left");
  const SettingDesc *pad_yaw_left = Settings_Find("bind_pad_cam_yaw_left");
  CHECK(key_up && key_down && key_left && pad_left && pad_yaw_left);
  if (!key_up || !key_down || !key_left || !pad_left || !pad_yaw_left) return;

  /* A shoot row shares an SNES button instead of taking it from the action
   * stages, but still takes a control from another shoot row. */
  const uint32 z = INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_Z, false);
  const uint32 i = INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_I, false);
  CHECK(InputMap_ApplyBinding(key_down, z) == kSettingChange_Applied);
  CHECK(g_settings.input_bind[kInputClass_Keyboard][kInputAction_B] == z);
  CHECK(g_settings.input_bind[kInputClass_Keyboard][kInputAction_ShootDown] == z);
  CHECK(InputMap_ApplyBinding(key_up, i) == kSettingChange_Applied);
  CHECK(InputMap_ApplyBinding(key_left, i) == kSettingChange_Applied);
  CHECK(!g_settings.input_bind[kInputClass_Keyboard][kInputAction_ShootUp]);
  CHECK(g_settings.input_bind[kInputClass_Keyboard][kInputAction_ShootLeft] == i);

  /* A right-stick direction replaces only its camera direction; resetting the
   * camera row reclaims it through the same path the overlay uses. */
  const uint32 stick_left = INPUT_BIND_MAKE(kInputBind_PadAxis, SDL_GAMEPAD_AXIS_RIGHTX, true);
  CHECK(g_settings.input_bind[kInputClass_Gamepad][kInputAction_CamYawLeft] == stick_left);
  CHECK(InputMap_ApplyBinding(pad_left, stick_left) == kSettingChange_Applied);
  CHECK(!g_settings.input_bind[kInputClass_Gamepad][kInputAction_CamYawLeft]);
  CHECK(g_settings.input_bind[kInputClass_Gamepad][kInputAction_CamYawRight]);
  CHECK(InputMap_ApplyBinding(pad_yaw_left,
        InputMap_DefaultBinding(kInputAction_CamYawLeft, kInputClass_Gamepad)) ==
        kSettingChange_Applied);
  CHECK(g_settings.input_bind[kInputClass_Gamepad][kInputAction_CamYawLeft] == stick_left);
  CHECK(!g_settings.input_bind[kInputClass_Gamepad][kInputAction_ShootLeft]);

  /* Outside live flight the shared key is still SNES B and never shoots. */
  InputMap_SetTwinStickActive(false);
  InputMap_HandleKey(SDL_SCANCODE_Z, true, false);
  CHECK(InputMap_State() & (1u << kInputAction_B));
  CHECK(InputMap_TwinStickShot() == 0);
  /* In flight it only shoots; the newest press wins, release falls back. */
  InputMap_SetTwinStickActive(true);
  CHECK(!(InputMap_State() & (1u << kInputAction_B)));
  CHECK(InputMap_TwinStickShot() == 1 + 2);
  InputMap_HandleKey(SDL_SCANCODE_I, true, false);
  CHECK(InputMap_TwinStickShot() == 1 + 3);
  CHECK(InputMap_TwinStickShot() == 1 + 3);
  InputMap_HandleKey(SDL_SCANCODE_I, false, false);
  CHECK(InputMap_TwinStickShot() == 1 + 2);
  InputMap_HandleKey(SDL_SCANCODE_Z, false, false);
  CHECK(InputMap_TwinStickShot() == 0);
  InputMap_SetTwinStickActive(false);
  InputMap_Clear();
  Settings_Init();
}

static void TestAnalogAngelInput(void) {
  Settings_Init();
  InputMap_Clear();
  CHECK(SDL_InitSubSystem(SDL_INIT_GAMEPAD));
  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
  desc.axis_mask = (1u << SDL_GAMEPAD_AXIS_COUNT) - 1;
  desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  desc.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1;
  desc.name = "Analog angel test";
  const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
  CHECK(id != 0);
  if (!id) {
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    return;
  }
  SDL_Event event = {.type = SDL_EVENT_GAMEPAD_ADDED};
  event.gdevice.which = id;
  InputMap_HandleEvent(&event);
  g_settings.input_device = kInputDevice_Gamepad;
  CHECK(InputMap_AnalogAngel() == 0); /* Inactive outside live town play. */
  InputMap_SetAngelControlsActive(true);
  CHECK(InputMap_AnalogAngel() == AR_ANGEL_STICK_ENABLED);
  event.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
  event.gaxis.which = id;
  event.gaxis.axis = SDL_GAMEPAD_AXIS_LEFTX;
  event.gaxis.value = 1000;
  InputMap_HandleEvent(&event);
  CHECK(InputMap_AnalogAngel() == AR_ANGEL_STICK_ENABLED);
  CHECK(Settings_SetText(Settings_Find("input_stick_deadzone"), "25") == kSettingChange_Applied);
  event.gaxis.value = 7100; /* A release spike observed on the Fire's Xbox pad. */
  InputMap_HandleEvent(&event);
  CHECK(InputMap_AnalogAngel() == AR_ANGEL_STICK_ENABLED);
  CHECK(InputMap_State() == 0);
  g_settings.input_stick_as_dpad = false;
  event.gaxis.value = 6500;
  InputMap_HandleEvent(&event);
  event.gaxis.axis = SDL_GAMEPAD_AXIS_LEFTY;
  /* The radial deadzone accepts diagonal analog movement before either
   * component would count as a digital direction. */
  InputMap_HandleEvent(&event);
  CHECK(InputMap_AnalogAngel() != AR_ANGEL_STICK_ENABLED);
  CHECK(InputMap_State() == 0);
  g_settings.input_device = kInputDevice_Auto;
  CHECK(InputMap_GameInputClass() == kInputClass_Gamepad);
  InputMap_SetAngelControlsActive(false);
  InputMap_HandleKey(SDL_SCANCODE_Z, true, false);
  CHECK(InputMap_GameInputClass() == kInputClass_Keyboard);
  CHECK(InputMap_State() == (1u << kInputAction_B));
  CHECK(InputMap_AnalogAngel() == 0);
  InputMap_SetAngelControlsActive(true);
  CHECK(InputMap_GameInputClass() == kInputClass_Gamepad);
  CHECK(InputMap_State() == 0);
  InputMap_HandleKey(SDL_SCANCODE_Z, false, false);
  g_settings.input_device = kInputDevice_Keyboard;
  CHECK(InputMap_AnalogAngel() == 0);
  g_settings.input_device = kInputDevice_Gamepad;
  g_settings.input_stick_as_dpad = true;
  event.gaxis.value = 0;
  InputMap_HandleEvent(&event);
  event.gaxis.axis = SDL_GAMEPAD_AXIS_LEFTX;
  event.gaxis.value = 32767;
  InputMap_HandleEvent(&event);
  CHECK(InputMap_AnalogAngel() == ActRaiserAngel_EncodeStick(32767, 0, 25));
  event.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
  event.gbutton.which = id;
  event.gbutton.button = SDL_GAMEPAD_BUTTON_DPAD_LEFT;
  InputMap_HandleEvent(&event);
  CHECK(InputMap_AnalogAngel() == 0);
  CHECK(InputMap_State() == (1u << kInputAction_Left));
  InputMap_SetAngelControlsActive(false);
  CHECK(InputMap_State() == ((1u << kInputAction_Left) | (1u << kInputAction_Right)));
  InputMap_SetAngelControlsActive(true);
  event.type = SDL_EVENT_GAMEPAD_BUTTON_UP;
  InputMap_HandleEvent(&event);
  CHECK(InputMap_AnalogAngel() == ActRaiserAngel_EncodeStick(32767, 0, 25));
  CHECK(Settings_SetText(Settings_Find("input_analog_angel"), "Off") == kSettingChange_Applied);
  CHECK(InputMap_AnalogAngel() == 0);
  CHECK(InputMap_State() == (1u << kInputAction_Right));
  CHECK(Settings_Find("input_angel_deadzone") == NULL);
  InputMap_Clear();
  CHECK(InputMap_State() == 0);
  event.type = SDL_EVENT_GAMEPAD_REMOVED;
  event.gdevice.which = id;
  InputMap_HandleEvent(&event);
  CHECK(InputMap_AnalogAngel() == 0);
  InputMap_Shutdown();
  SDL_DetachVirtualJoystick(id);
  SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

static void TestStickDeadzoneCompatibility(void) {
  const char *path = "actraiser-stick-deadzone-test.ini";
  CHECK(WriteTextFile(path, "input_angel_deadzone = 25\n"));
  Settings_InitWithFile(path);
  CHECK(g_settings.input_stick_deadzone == 25);
  CHECK(WriteTextFile(path, "input_stick_deadzone = 30\ninput_angel_deadzone = 15\n"));
  Settings_InitWithFile(path);
  CHECK(g_settings.input_stick_deadzone == 30);
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "input_stick_deadzone = 30"));
  CHECK(!FileContains(path, "input_angel_deadzone"));
  remove(path);
}

static void TestSteamDeckInputPolicy(void) {
  Settings_Init();
  CHECK(SDL_InitSubSystem(SDL_INIT_GAMEPAD));
  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  desc.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1;
  desc.vendor_id = 0x28DE;
  desc.product_id = 0x11FF;
  desc.name = "Steam Virtual Gamepad";
  SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
  CHECK(id != 0);
  if (!id) {
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    return;
  }
  SDL_Event event = {.type = SDL_EVENT_GAMEPAD_ADDED};
  event.gdevice.which = id;
  InputMap_HandleEvent(&event);
  /* Steam's generic virtual controller also exists on ordinary desktop PCs. */
  CHECK(InputMap_DeviceMode() == kInputDevice_Auto);
  CHECK(InputMap_GameInputClass() == kInputClass_Keyboard);
  InputMap_HandleKey(SDL_SCANCODE_Z, true, false);
  CHECK(InputMap_State() == (1u << kInputAction_B));
  InputMap_Shutdown();
  CHECK(SDL_DetachVirtualJoystick(id));

  desc.product_id = 0x1205;
  desc.name = "Steam Deck";
  id = SDL_AttachVirtualJoystick(&desc);
  CHECK(id != 0);
  if (!id) {
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    return;
  }
  /* Boot enumeration detects the built-in controller before its first press. */
  Test_SetEnv("AR_GAMEPAD_POLL_THREAD", "0", 1);
  InputMap_Init();
  Test_UnsetEnv("AR_GAMEPAD_POLL_THREAD");
  CHECK(g_settings.input_device == kInputDevice_Auto);
  CHECK(InputMap_DeviceMode() == kInputDevice_Gamepad);
  CHECK(InputMap_GameInputClass() == kInputClass_Gamepad);
  CHECK(InputMap_GamepadCount() == 1 && !InputMap_GamepadIsActive());
  SDL_Gamepad *pad = SDL_OpenGamepad(id);
  CHECK(pad != NULL);
  if (pad) {
    SDL_Joystick *joystick = SDL_GetGamepadJoystick(pad);
    /* The keyboard twin can be processed before the gamepad event. */
    CHECK(SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_SOUTH, true));
    SDL_UpdateJoysticks();
    CHECK(InputMap_GamepadIsActive());
    CHECK(InputMap_GamepadIsActive());
    CHECK(SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_SOUTH, false));
    SDL_UpdateJoysticks();
    CHECK(!InputMap_GamepadIsActive());
    SDL_CloseGamepad(pad);
  }
  CHECK(!InputMap_ShouldAcceptKeyboard(InputMap_DeviceMode(), true, false));
  char hint[64];
  CHECK(InputMap_GameActionHint(hint, sizeof(hint), kInputAction_B));
  CHECK(!strcmp(hint, "A"));
  g_settings.input_bind[kInputClass_Keyboard][kInputAction_CamYawRight] =
      INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_UP, false);
  InputMap_HandleKey(SDL_SCANCODE_UP, true, false);
  InputMap_HandleKey(SDL_SCANCODE_S, true, false);
  CHECK(InputMap_AnalogAction(kInputAction_CamYawRight) == 0.0f);
  CHECK(!InputMap_GameActionHeld(kInputAction_SimDescribe));
  InputMap_Clear();
  event.gbutton.which = id;
  event.gbutton.button = SDL_GAMEPAD_BUTTON_SOUTH;
  for (int tap = 0; tap < 4; ++tap) {
    /* Neither a keyboard-first twin nor a repeat after release adds a press. */
    InputMap_HandleKey(SDL_SCANCODE_Z, true, false);
    CHECK(InputMap_State() == 0);
    event.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
    InputMap_HandleEvent(&event);
    CHECK(InputMap_State() == (1u << kInputAction_B));
    event.type = SDL_EVENT_GAMEPAD_BUTTON_UP;
    InputMap_HandleEvent(&event);
    InputMap_HandleKey(SDL_SCANCODE_Z, true, true);
    CHECK(InputMap_State() == 0);
    InputMap_HandleKey(SDL_SCANCODE_Z, false, false);
  }
  CHECK(!InputMap_GamepadIsActive());
  InputMap_HandleKey(SDL_SCANCODE_Z, true, false);
  CHECK(InputMap_State() == 0); /* Deck policy has no timing dependency. */
  InputMap_HandleKey(SDL_SCANCODE_Z, false, false);
  g_settings.input_device = kInputDevice_Keyboard;
  CHECK(InputMap_DeviceMode() == kInputDevice_Keyboard);
  CHECK(InputMap_GameInputClass() == kInputClass_Keyboard);
  CHECK(InputMap_ShouldAcceptKeyboard(InputMap_DeviceMode(), true, false));
  InputMap_HandleKey(SDL_SCANCODE_Z, true, false);
  CHECK(InputMap_State() == (1u << kInputAction_B));
  InputMap_HandleKey(SDL_SCANCODE_Z, false, false);
  g_settings.input_device = kInputDevice_Auto;
  event.type = SDL_EVENT_GAMEPAD_REMOVED;
  event.gdevice.which = id;
  InputMap_HandleEvent(&event);
  CHECK(InputMap_ShouldAcceptKeyboard(InputMap_DeviceMode(), false, false));
  CHECK(InputMap_GameInputClass() == kInputClass_Keyboard);
  InputMap_HandleKey(SDL_SCANCODE_Z, true, false);
  CHECK(InputMap_State() == (1u << kInputAction_B));
  InputMap_Shutdown();
  CHECK(InputMap_DeviceMode() == kInputDevice_Auto);
  CHECK(SDL_DetachVirtualJoystick(id));
  SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

static void TestInputBindings(void) {
  ClearSettingsEnv();
  Settings_Init();

  const SettingDesc *key_b = Settings_Find("bind_key_b");
  const SettingDesc *menu_style = Settings_Find("sim_menu_style");
  const SettingDesc *sim_scale = Settings_Find("sim_menu_scale_percent");
  CHECK(menu_style && menu_style->category == kSettingCat_Simulation);
  CHECK(sim_scale && sim_scale->category == kSettingCat_Simulation);
  CHECK(g_settings.sim_menu_scale_percent == 50);
  CHECK(!Settings_IsDebugOnly(sim_scale) && !Settings_IsMenuVisible(sim_scale));
  CHECK(!Settings_IsAvailable(sim_scale));
  CHECK(g_settings.sim_menu_style == 0);
  g_settings.sim3d_mode = false;
  CHECK(Settings_IsAvailable(menu_style));
  CHECK(Settings_SetLong(menu_style, 1) == kSettingChange_Applied);
  CHECK(g_settings.sim_menu_style == 1);
  CHECK(Settings_IsMenuVisible(sim_scale) && Settings_IsAvailable(sim_scale)); /* Independent of the 3D renderer. */
  CHECK(sim_scale->minval == 50 && sim_scale->maxval == 100 && sim_scale->step == 5);
  CHECK(Settings_SetLong(sim_scale, 80) == kSettingChange_Applied);
  CHECK(g_settings.sim_menu_scale_percent == 80);
  CHECK(Settings_SetLong(sim_scale, 200) == kSettingChange_Applied);
  CHECK(g_settings.sim_menu_scale_percent == 100);
  CHECK(Settings_SetLong(sim_scale, 25) == kSettingChange_Applied);
  CHECK(g_settings.sim_menu_scale_percent == 50);
  CHECK(Settings_SetText(sim_scale, "75") == kSettingChange_Applied);
  CHECK(g_settings.sim_menu_scale_percent == 75);
  const SettingDesc *quick_use = Settings_Find("native_menu_quick_use");
  CHECK(quick_use && quick_use->category == kSettingCat_Enhancements);
  CHECK(quick_use->game_change_kind == kSettingGameChange_QualityOfLife);
  CHECK(Settings_IsMenuVisible(quick_use) && !Settings_IsDebugOnly(quick_use));
  CHECK(!g_settings.native_menu_quick_use && !quick_use->sticky);
  CHECK(Settings_SetLong(quick_use, 1) == kSettingChange_Applied);
  CHECK(g_settings.native_menu_quick_use && g_settings.sim_menu_style == 1);
  CHECK(Settings_Find("bind_key_sim_describe"));
  CHECK(Settings_Find("bind_pad_sim_describe"));
  CHECK(g_settings.input_bind[kInputClass_Keyboard][kInputAction_SimDescribe] ==
        INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_S, false));
  CHECK(g_settings.input_bind[kInputClass_Gamepad][kInputAction_SimDescribe] ==
        INPUT_BIND_MAKE(kInputBind_PadButton, SDL_GAMEPAD_BUTTON_NORTH, false));
  const uint32 describe = g_settings.input_bind[kInputClass_Keyboard][kInputAction_SimDescribe];
  CHECK(InputMap_ApplyBinding(Settings_Find("bind_key_sim_describe"), describe) ==
        kSettingChange_Unchanged);
  CHECK(g_settings.input_bind[kInputClass_Keyboard][kInputAction_X] == describe);
  InputMap_HandleKey(SDL_SCANCODE_S, true, false);
  CHECK(InputMap_GameActionHeld(kInputAction_SimDescribe));
  InputMap_HandleKey(SDL_SCANCODE_S, false, false);
  CHECK(!InputMap_GameActionHeld(kInputAction_SimDescribe));
  const SettingDesc *key_a = Settings_Find("bind_key_a");
  const SettingDesc *pad_b = Settings_Find("bind_pad_b");
  const SettingDesc *pad_menu = Settings_Find("bind_pad_menu");
  CHECK(key_b && key_a && pad_b && pad_menu);
  CHECK(key_b->type == kSettingType_Binding);
  /* Host actions are gamepad-only; there is no keyboard twin. */
  CHECK(Settings_Find("bind_key_menu") == NULL);

  /* Magic cycle is the deliberate exception (input_map.h): a debug control,
   * not a route into or out of the menu, so it carries BOTH rows. It defaults
   * to keyboard M and to no pad button at all — the cheat must not ride a
   * button an ordinary session presses. Binding it is still inert until the
   * Cheats tab arms it, so the default row is safe to publish. */
  const SettingDesc *key_cycle = Settings_Find("bind_key_magic_cycle");
  const SettingDesc *pad_cycle = Settings_Find("bind_pad_magic_cycle");
  CHECK(key_cycle && pad_cycle);
  CHECK(g_settings.input_bind[kInputClass_Keyboard][kInputAction_MagicCycle] ==
        INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_M, false));
  CHECK(g_settings.input_bind[kInputClass_Gamepad][kInputAction_MagicCycle] == 0);
  const SettingDesc *key_compare = Settings_Find("bind_key_render_compare");
  const SettingDesc *pad_compare = Settings_Find("bind_pad_render_compare");
  CHECK(key_compare && pad_compare);
  CHECK(g_settings.input_bind[kInputClass_Keyboard][kInputAction_RenderCompare] == 0);
  CHECK(g_settings.input_bind[kInputClass_Gamepad][kInputAction_RenderCompare] == 0);
  const SettingDesc *cycle_cheat = Settings_Find("cheat_magic_cycle");
  CHECK(cycle_cheat != NULL);
  CHECK(!g_settings.cheat_magic_cycle);

  CHECK(g_settings.input_bind[kInputClass_Keyboard][kInputAction_B] ==
        INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_Z, false));
  CHECK(g_settings.input_bind[kInputClass_Gamepad][kInputAction_B] ==
        INPUT_BIND_MAKE(kInputBind_PadButton, SDL_GAMEPAD_BUTTON_SOUTH, false));
  CHECK(g_settings.input_bind[kInputClass_Gamepad][kInputAction_Menu] ==
        INPUT_BIND_MAKE(kInputBind_PadButton, SDL_GAMEPAD_BUTTON_LEFT_STICK, false));

  char text[64];
  /* R7: keys persist as "Key <scancode> <name>" — the NUMBER is authoritative
   * because SDL scancode names are documented as platform-unstable ("Left GUI"
   * vs "Left Windows"; RETURN and RETURN2 both "Return"), which silently reset
   * bindings when a config moved between platforms. The name is a readability
   * tail the parser ignores. Not "#40": a space-preceded '#' would be eaten by
   * the ini inline-comment stripper. */
  Settings_FormatValue(key_b, text, sizeof(text));
  CHECK(!strcmp(text, "Key 29 Z"));
  /* The numeric field alone is enough, extra name text is ignored, and the
   * legacy name-only form still loads. All three land on the same binding. */
  const uint32 z_binding = INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_Z, false);
  uint32 parsed = 0;
  CHECK(InputMap_ParseBinding("Key 29", &parsed) && parsed == z_binding);
  CHECK(InputMap_ParseBinding("Key 29 Z", &parsed) && parsed == z_binding);
  CHECK(InputMap_ParseBinding("Key 29 whatever", &parsed) && parsed == z_binding);
  CHECK(InputMap_ParseBinding("Key Z", &parsed) && parsed == z_binding);
  /* A scancode whose NAME is itself a digit must still resolve by name, not be
   * misread as a scancode number ("1" is SDL_SCANCODE_1 == 30, not scancode 1). */
  CHECK(InputMap_ParseBinding("Key 1", &parsed) &&
        parsed == INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_1, false));
  /* Out-of-range numbers are rejected rather than silently clamped. */
  CHECK(!InputMap_ParseBinding("Key 99999", &parsed));
  /* The menu shows the readable form, never the storage spelling. */
  InputMap_DescribeBinding(text, sizeof(text), z_binding);
  CHECK(!strcmp(text, "Key Z"));
  Settings_FormatValue(pad_b, text, sizeof(text));
  CHECK(!strcmp(text, "Pad A / south"));

  /* Rebinding B to the key A already holds must clear A, not duplicate it. */
  CHECK(InputMap_ApplyBinding(key_b, INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_X, false)) ==
        kSettingChange_Applied);
  CHECK(g_settings.input_bind[kInputClass_Keyboard][kInputAction_B] ==
        INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_X, false));
  CHECK(g_settings.input_bind[kInputClass_Keyboard][kInputAction_A] == 0);
  Settings_FormatValue(key_a, text, sizeof(text));
  CHECK(!strcmp(text, "Unbound"));

  /* Reset restores that row's own default, not a shared zero. */
  CHECK(Settings_Reset(key_b) == kSettingChange_Applied);
  CHECK(g_settings.input_bind[kInputClass_Keyboard][kInputAction_B] ==
        INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_Z, false));

  /* Axis bindings keep their direction across the text round trip. */
  const SettingDesc *pad_up = Settings_Find("bind_pad_up");
  CHECK(InputMap_ApplyBinding(pad_up, INPUT_BIND_MAKE(kInputBind_PadAxis, SDL_GAMEPAD_AXIS_LEFTY,
                                                      true)) == kSettingChange_Applied);
  Settings_FormatValue(pad_up, text, sizeof(text));
  CHECK(!strcmp(text, "Pad L-Stick Up"));
  CHECK(Settings_SetText(pad_up, text) == kSettingChange_Unchanged);

  /* A held trigger remains held inside the press/release hysteresis band.
   * This is the exact sequence hold-to-comparison uses: the initial edge
   * crosses 20000, natural trigger settling must not turn it into a click,
   * and only crossing back below 12000 releases it. */
  const uint32 positive_axis =
      INPUT_BIND_MAKE(kInputBind_PadAxis, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, false);
  CHECK(InputMap_AxisBindingHeld(positive_axis, 21000, false));
  CHECK(InputMap_AxisBindingHeld(positive_axis, 16000, true));
  CHECK(!InputMap_AxisBindingHeld(positive_axis, 11000, true));

  /* Keyboard auto-repeat is not a new physical press. Preserve SDL's repeat
   * signal all the way to host-action dispatch so a held key such as Tab can
   * never retrigger comparison, even if the platform reports an unusual
   * intervening release before the repeated down event. */
  g_settings.input_bind[kInputClass_Keyboard][kInputAction_RenderCompare] =
      INPUT_BIND_MAKE(kInputBind_Key, SDL_SCANCODE_TAB, false);
  InputMap_Clear();
  s_input_action_calls = 0;
  InputMap_SetActionHandler(InputActionObserved);
  InputMap_HandleKey(SDL_SCANCODE_TAB, true, false);
  InputMap_HandleKey(SDL_SCANCODE_TAB, true, true);
  CHECK(s_input_action_calls == 1);
  InputMap_HandleKey(SDL_SCANCODE_TAB, false, false);
  InputMap_HandleKey(SDL_SCANCODE_TAB, true, true);
  CHECK(s_input_action_calls == 1);
  InputMap_HandleKey(SDL_SCANCODE_TAB, false, false);
  InputMap_HandleKey(SDL_SCANCODE_TAB, true, false);
  CHECK(s_input_action_calls == 2);
  InputMap_HandleKey(SDL_SCANCODE_TAB, false, false);
  InputMap_SetActionHandler(NULL);
  InputMap_Clear();

  /* Some controller drivers can repeat button-down events while a button is
   * held. Edge host actions must ignore those repeats, then re-arm only after
   * the matching release. Render comparison depends on this: one sustained
   * hold selects picture-in-picture and must never keep flipping base views. */
  g_settings.input_bind[kInputClass_Gamepad][kInputAction_RenderCompare] =
      INPUT_BIND_MAKE(kInputBind_PadButton, SDL_GAMEPAD_BUTTON_GUIDE, false);
  InputMap_Clear();
  s_input_action_calls = 0;
  InputMap_SetActionHandler(InputActionObserved);
  InputMap_HandlePadButton(SDL_GAMEPAD_BUTTON_GUIDE, true);
  InputMap_HandlePadButton(SDL_GAMEPAD_BUTTON_GUIDE, true);
  CHECK(s_input_action_calls == 1);
  CHECK(s_last_input_action == kInputAction_RenderCompare);
  CHECK(InputMap_ActionHeld(kInputAction_RenderCompare));
  InputMap_HandlePadButton(SDL_GAMEPAD_BUTTON_GUIDE, false);
  CHECK(s_input_action_calls == 1);
  CHECK(!InputMap_ActionHeld(kInputAction_RenderCompare));
  InputMap_HandlePadButton(SDL_GAMEPAD_BUTTON_GUIDE, true);
  CHECK(s_input_action_calls == 2);
  InputMap_HandlePadButton(SDL_GAMEPAD_BUTTON_GUIDE, false);
  InputMap_SetActionHandler(NULL);
  InputMap_Clear();

  /* Camera actions default to the right stick (signed, sharing one axis) and
   * the triggers, and are analog rather than edge-dispatched. */
  CHECK(INPUT_ACTION_IS_ANALOG(kInputAction_CamYawLeft));
  CHECK(INPUT_ACTION_IS_ANALOG(kInputAction_CamZoomOut));
  CHECK(!INPUT_ACTION_IS_ANALOG(kInputAction_CamReset));
  CHECK(g_settings.input_bind[kInputClass_Gamepad][kInputAction_CamYawLeft] ==
        INPUT_BIND_MAKE(kInputBind_PadAxis, SDL_GAMEPAD_AXIS_RIGHTX, true));
  CHECK(g_settings.input_bind[kInputClass_Gamepad][kInputAction_CamYawRight] ==
        INPUT_BIND_MAKE(kInputBind_PadAxis, SDL_GAMEPAD_AXIS_RIGHTX, false));
  CHECK(g_settings.input_bind[kInputClass_Gamepad][kInputAction_CamPitchUp] ==
        INPUT_BIND_MAKE(kInputBind_PadAxis, SDL_GAMEPAD_AXIS_RIGHTY, true));
  CHECK(g_settings.input_bind[kInputClass_Gamepad][kInputAction_CamZoomIn] ==
        INPUT_BIND_MAKE(kInputBind_PadAxis, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, false));
  CHECK(g_settings.input_bind[kInputClass_Gamepad][kInputAction_CamReset] ==
        INPUT_BIND_MAKE(kInputBind_PadButton, SDL_GAMEPAD_BUTTON_RIGHT_STICK, false));
  /* Camera keys are unbound by default: the desktop path is the mouse. */
  CHECK(g_settings.input_bind[kInputClass_Keyboard][kInputAction_CamYawLeft] == 0);
  /* Two rows legitimately share the right-stick X axis with opposite signs;
   * the duplicate-steal pass must not treat them as a collision. */
  const SettingDesc *yaw_left = Settings_Find("bind_pad_cam_yaw_left");
  CHECK(yaw_left);
  Settings_FormatValue(yaw_left, text, sizeof(text));
  CHECK(!strcmp(text, "Pad R-Stick Left"));
  CHECK(Settings_SetText(yaw_left, text) == kSettingChange_Unchanged);
  CHECK(g_settings.input_bind[kInputClass_Gamepad][kInputAction_CamYawRight] ==
        INPUT_BIND_MAKE(kInputBind_PadAxis, SDL_GAMEPAD_AXIS_RIGHTX, false));

  /* The whole table survives a save/load cycle. */
  const char *path = "actraiser-settings-bindings-test.ini";
  CHECK(Settings_Save(path));
  uint32 saved[kSettingsInputClasses][kSettingsInputActions];
  memcpy(saved, g_settings.input_bind, sizeof(saved));
  Settings_Init();
  CHECK(memcmp(saved, g_settings.input_bind, sizeof(saved)) != 0);
  CHECK(Settings_Load(path));
  CHECK(memcmp(saved, g_settings.input_bind, sizeof(saved)) == 0);
  CHECK(g_settings.sim_menu_style == 1);
  CHECK(g_settings.native_menu_quick_use);
  CHECK(g_settings.sim_menu_scale_percent == 75);
  remove(path);
}

/* R6: a pinned scale percentage is defined in source-pixels-per-OUTPUT-pixel,
 * and SDL_WINDOW_HIGH_PIXEL_DENSITY makes the output PHYSICAL pixels — so the
 * pinned value must be multiplied by the display's pixel density to keep its
 * apparent size. Auto (0) must pass through untouched: those paths derive from
 * the output size and are already density-correct. */
static void TestScalePercentToOutput(void) {
  Settings_SetHostPixelDensity(1.0f);
  CHECK(Settings_HostPixelDensity() == 1.0f);
  CHECK(Settings_ScalePercentToOutput(100) == 100);
  CHECK(Settings_ScalePercentToOutput(250) == 250);

  Settings_SetHostPixelDensity(2.0f); /* Retina */
  CHECK(Settings_ScalePercentToOutput(100) == 200);
  CHECK(Settings_ScalePercentToOutput(250) == 500);
  CHECK(Settings_ScalePercentToOutput(0) == 0);   /* auto untouched */
  CHECK(Settings_ScalePercentToOutput(-1) == -1); /* sentinel untouched */

  Settings_SetHostPixelDensity(1.5f); /* Wayland fractional */
  CHECK(Settings_ScalePercentToOutput(100) == 150);
  CHECK(Settings_ScalePercentToOutput(75) == 113); /* rounds, never 0 */

  /* A bogus density can never zero out or invert a pinned scale. */
  Settings_SetHostPixelDensity(0.0f);
  CHECK(Settings_HostPixelDensity() == 1.0f);
  CHECK(Settings_ScalePercentToOutput(100) == 100);
  Settings_SetHostPixelDensity(-3.0f);
  CHECK(Settings_HostPixelDensity() == 1.0f);
  CHECK(Settings_ScalePercentToOutput(1) == 1);
  Settings_SetHostPixelDensity(1.0f); /* restore for later tests */
}

/* The launcher selects portable/custom/per-user CWD before data IO. */
static void TestUserDataFile(void) {
  char buf[1024];
  UserDataFile(buf, sizeof buf, "settings.ini");
  CHECK(strcmp(buf, "settings.ini") == 0);

  char srm[1024];
  UserDataFile(srm, sizeof srm, "saves/save.srm");
  CHECK(strcmp(srm, "saves/save.srm") == 0);
  char short_path[4] = "old";
  UserDataFile(short_path, sizeof(short_path), "settings.ini");
  CHECK(!short_path[0]);
}

/* W4-2: the "Rim light" row must disappear when the renderer cannot honour the
 * custom blend mode the effect needs, rather than offering a toggle that does
 * nothing. present.c owns the real flag and latches it on the first failed
 * SDL_SetTextureBlendMode; this drives the availability predicate directly. */
static void TestRimLightAvailabilityFollowsBlendSupport(void) {
  const SettingDesc *rim = Settings_Find("sim3d_rim_light");
  CHECK(rim != NULL);
  if (!rim) return;

  const bool restore_support = s_sim_rim_mask_supported;
  const int restore_mode = g_settings.sim3d_mode;
  const bool restore_separated = g_settings.sim3d_separated_composite;
  const bool restore_billboards = g_settings.sim3d_object_billboards;

  /* The row is gated on BOTH the sim-3D stage being enabled and the blend mode
   * being usable, so enable the stage first — otherwise this would pass for the
   * wrong reason (unavailable either way) and prove nothing. */
  g_settings.sim3d_mode = 1;
  g_settings.sim3d_separated_composite = true;
  g_settings.sim3d_object_billboards = true;

  s_sim_rim_mask_supported = true;
  CHECK(Settings_IsAvailable(rim));

  /* Unsupported blend mode alone must remove the row. */
  s_sim_rim_mask_supported = false;
  CHECK(!Settings_IsAvailable(rim));

  /* Restoring support brings it back — so the flag is demonstrably what decides
   * it, not some unrelated precondition. */
  s_sim_rim_mask_supported = true;
  CHECK(Settings_IsAvailable(rim));

  /* The stage gate still dominates: no blend support in the world makes an
   * unimplemented stage available. */
  g_settings.sim3d_mode = 0;
  CHECK(!Settings_IsAvailable(rim));

  s_sim_rim_mask_supported = restore_support;
  g_settings.sim3d_mode = restore_mode;
  g_settings.sim3d_separated_composite = restore_separated;
  g_settings.sim3d_object_billboards = restore_billboards;
}

static void TestEffectAvailabilityFollowsRendererSupport(void) {
  const SettingDesc *lighting = Settings_Find("sim3d_effect_lighting");
  const SettingDesc *particles = Settings_Find("sim3d_particles");
  const SettingDesc *action_lighting = Settings_Find("action_effect_lighting");
  const SettingDesc *action_particles = Settings_Find("action_effect_particles");
  const SettingDesc *environment = Settings_Find("action_environmental_effects");
  CHECK(lighting != NULL && particles != NULL && action_lighting != NULL &&
        action_particles != NULL && environment != NULL);
  if (!lighting || !particles || !action_lighting || !action_particles || !environment) return;
  const bool restore_support = s_effect_renderer_supported;
  const int restore_mode = g_settings.sim3d_mode;
  const bool restore_separated = g_settings.sim3d_separated_composite;
  const bool restore_ground = g_settings.sim3d_ground_projection;
  g_settings.sim3d_mode = 1;
  g_settings.sim3d_separated_composite = true;
  g_settings.sim3d_ground_projection = true;
  s_effect_renderer_supported = true;
  CHECK(Settings_IsAvailable(lighting));
  CHECK(Settings_IsAvailable(particles));
  CHECK(Settings_IsAvailable(action_lighting));
  CHECK(Settings_IsAvailable(action_particles));
  CHECK(Settings_IsAvailable(environment));
  s_effect_renderer_supported = false;
  CHECK(!Settings_IsAvailable(lighting));
  CHECK(!Settings_IsAvailable(particles));
  CHECK(!Settings_IsAvailable(action_lighting));
  CHECK(!Settings_IsAvailable(action_particles));
  CHECK(!Settings_IsAvailable(environment));
  s_effect_renderer_supported = restore_support;
  g_settings.sim3d_mode = restore_mode;
  g_settings.sim3d_separated_composite = restore_separated;
  g_settings.sim3d_ground_projection = restore_ground;
}

static void TestAction3DMode(void) {
  const char *path="actraiser-action-3d-mode-test.ini";
  ClearSettingsEnv();
  Settings_Init();
  const SettingDesc *mode=Settings_Find("diorama_mode");
  CHECK(mode&&mode->type==kSettingType_Enum&&mode->enum_count==3&&mode->apply==kApply_Callback);
  if(!mode)return;
  const char *names[]={"Off","Diorama","Voxel 3D"};
  for(int i=0;i<kAction3D_Count;++i){
    CHECK(Settings_SetText(mode,names[i])!=kSettingChange_Rejected);
    CHECK(g_settings.diorama_mode==i&&Diorama_ModeIsOn()==(i!=0));
    CHECK(Settings_Save(path));
    Settings_InitWithFile(path);
    CHECK(g_settings.diorama_mode==i);
    char value[32];
    Settings_FormatValue(mode, value, sizeof(value));
    CHECK(!strcmp(value, names[i]));
  }
  CHECK(WriteTextFile(path, "diorama_mode = On\n"));
  Settings_InitWithFile(path);
  CHECK(g_settings.diorama_mode==kAction3D_Diorama);
  CHECK(Settings_SetText(mode,"false")==kSettingChange_Applied);
  CHECK(g_settings.diorama_mode==kAction3D_Off);
  CHECK(Settings_SetText(mode,"2")==kSettingChange_Applied);
  CHECK(g_settings.diorama_mode==kAction3D_Voxel);
  CHECK(Settings_SetText(mode,"invalid")==kSettingChange_Rejected);
  CHECK(g_settings.diorama_mode==kAction3D_Voxel);
  Settings_FallBackToDiorama();
  CHECK(g_settings.diorama_mode==kAction3D_Diorama);
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "diorama_mode = Voxel 3D\n"));
  CHECK(Settings_SetLong(mode, kAction3D_Diorama)==kSettingChange_Applied);
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "diorama_mode = Diorama\n"));
  CHECK(Settings_Reset(mode)==kSettingChange_Applied);
  CHECK(g_settings.diorama_mode==kAction3D_Off);
  remove(path);
}

static void TestGraphicsPresets(void) {
  const char *path = "actraiser-graphics-presets-test.ini";
  remove(path);
  ClearSettingsEnv();
  Settings_ClearConfigLayer();
  Settings_InitWithFile(path);
  Settings_FinalizeDisplayMode();
  const SettingDesc *preset = Settings_Find("graphics_preset");
  const SettingDesc *environment = Settings_Find("action_environmental_effects");
  CHECK(preset && Settings_IsMenuVisible(preset));
  CHECK(g_settings.graphics_preset == kGraphicsPreset_Classic);
  CHECK(!Settings_GraphicsPresetModified());
  CHECK(!g_settings.hd_mode7 && !g_settings.hd_replacements && !g_settings.hd_town_filter);
  CHECK(!g_settings.action_environmental_effects && !g_settings.gpu_fx_rim);
  CHECK(Settings_MatchesGraphicsPreset(environment));

  g_settings.pixel_aspect = kPixelAspect_Square;
  g_settings.extended_aspect = kScreenAspect_169;
  g_settings.render_resolution = kRenderResolution_720p;
  g_settings.sim_menu_style = 1;
  g_settings.sim_view_range = 128;
  g_settings.hud_scale_percent = 125;
  g_settings.localization_font_scale_percent = 150;
  g_settings.crt_enabled = true;
  g_settings.gpu_interp_enabled = true;
  g_settings.diorama_hud_flat = false;
  g_settings.diorama_layer_bg3 = false;
  g_settings.diorama_camera_mode = kDioramaCam_Free;
  const int display = g_settings.display_mode;
  CHECK(!Settings_GraphicsPresetModified());
  CHECK(!Settings_MatchesGraphicsPreset(Settings_Find("pixel_aspect")));
  for (int i = kGraphicsPreset_Enhanced; i <= kGraphicsPreset_Ultra; ++i) {
    CHECK(Settings_SetLong(preset, i) == kSettingChange_Applied);
    CHECK(g_settings.graphics_preset == i && !Settings_GraphicsPresetModified());
    CHECK(g_settings.hd_mode7 && g_settings.hd_town_filter && g_settings.hd_replacements);
    CHECK(g_settings.action_environmental_effects && g_settings.action_effect_lighting &&
          g_settings.action_effect_particles);
    CHECK(g_settings.diorama_mode == (i == kGraphicsPreset_Enhanced ? kAction3D_Off :
          i == kGraphicsPreset_Low ? kAction3D_Diorama : kAction3D_Voxel));
    CHECK(g_settings.sim3d_mode == (i >= kGraphicsPreset_Low));
    CHECK(g_settings.sim3d_world_navigation == (i >= kGraphicsPreset_Low));
    CHECK(g_settings.scene_supersampling == (i == kGraphicsPreset_Ultra));
    CHECK(g_settings.pixel_aspect == kPixelAspect_Square && g_settings.display_mode == display);
    CHECK(g_settings.extended_aspect == kScreenAspect_169 &&
          g_settings.render_resolution == kRenderResolution_720p);
    CHECK(g_settings.sim_menu_style == 1 && g_settings.sim_view_range == 128);
    CHECK(g_settings.hud_scale_percent == 125 && g_settings.localization_font_scale_percent == 150);
    CHECK(g_settings.crt_enabled && g_settings.gpu_interp_enabled);
    CHECK(!g_settings.diorama_hud_flat && !g_settings.diorama_layer_bg3);
    CHECK(g_settings.diorama_camera_mode == kDioramaCam_Free);
  }
  CHECK(g_settings.diorama_skybox == kDioramaSky_Only && !g_settings.diorama_shoebox &&
        !Settings_DioramaUsesBackdrop());
  CHECK(g_settings.sim3d_voxel_preset == kSimBackgroundVoxelPreset_Quality);
  CHECK(g_settings.sim3d_sky_palace_volumetric && g_settings.sim3d_soft_shadows);
  CHECK(g_settings.scene_antialiasing == kSceneAntiAliasing_Smaa);
  CHECK(g_settings.gpu_fx_dof && g_settings.gpu_fx_edgeaa &&
        g_settings.gpu_fx_rim && g_settings.gpu_fx_shadow);
  CHECK(Settings_SetLong(environment, 0) == kSettingChange_Applied);
  CHECK(Settings_GraphicsPresetModified() && !Settings_MatchesGraphicsPreset(environment));
  CHECK(Settings_MatchesGraphicsPreset(Settings_Find("diorama_mode")));
  const SettingDesc *supersampling = Settings_Find("scene_supersampling");
  CHECK(Settings_SetLong(supersampling, 0) == kSettingChange_Applied);
  CHECK(Settings_Reset(supersampling) == kSettingChange_Applied);
  CHECK(g_settings.scene_supersampling && !g_settings.action_environmental_effects);
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "graphics_preset = 3D Ultra\n"));
  Settings_InitWithFile(path);
  CHECK(g_settings.graphics_preset == kGraphicsPreset_Ultra && Settings_GraphicsPresetModified());
  CHECK(!g_settings.action_environmental_effects);
  CHECK(Settings_SetLong(environment, 1) == kSettingChange_Applied);
  CHECK(!Settings_GraphicsPresetModified());
  Settings_FallBackToDiorama();
  CHECK(!Settings_GraphicsPresetModified());
  Settings_ApplyRenderCapabilities(0);
  CHECK(!Settings_GraphicsPresetModified());
  CHECK(Settings_SetLong(preset, kGraphicsPreset_Classic) == kSettingChange_Applied);
  CHECK(!Settings_GraphicsPresetModified());
  CHECK(Settings_SetLong(preset, kGraphicsPreset_Ultra) == kSettingChange_Applied);
  CHECK(!g_settings.sim3d_mode && !g_settings.action_environmental_effects);
  CHECK(!Settings_GraphicsPresetModified());
  Settings_ApplyRenderCapabilities(kRenderFeature_All);
  CHECK(g_settings.sim3d_mode && g_settings.action_environmental_effects);
  CHECK(WriteTextFile(path, "action_environmental_effects = Off\ngraphics_preset = 3D Ultra\n"));
  CHECK(Settings_Load(path));
  CHECK(Settings_GraphicsPresetModified() && !g_settings.action_environmental_effects);
  CHECK(Settings_Reset(preset) == kSettingChange_Applied);
  CHECK(!Settings_GraphicsPresetModified() && g_settings.action_environmental_effects);
  CHECK(WriteTextFile(path, "action_effect_particles = Off\n"));
  Settings_InitWithFile(path);
  CHECK(g_settings.graphics_preset == kGraphicsPreset_Custom && !Settings_GraphicsPresetModified());
  CHECK(!g_settings.action_effect_particles && g_settings.action_effect_lighting);
  CHECK(!Settings_MatchesGraphicsPreset(environment));
  /* A legacy setup survives cycling stock presets and rebooting. */
  CHECK(Settings_SetLong(preset, kGraphicsPreset_Classic) == kSettingChange_Applied);
  CHECK(Settings_SetLong(preset, kGraphicsPreset_Ultra) == kSettingChange_Applied);
  CHECK(Settings_SetLong(Settings_Find("reduced_motion"), 1) == kSettingChange_Applied);
  CHECK(!Settings_GraphicsPresetModified());
  CHECK(Settings_Save(path));
  CHECK(!FileContains(path, "custom_graphics.reduced_motion"));
  Settings_InitWithFile(path);
  CHECK(g_settings.reduced_motion && g_settings.action_effect_particles);
  CHECK(Settings_SetLong(preset, kGraphicsPreset_Custom) == kSettingChange_Applied);
  CHECK(!g_settings.action_effect_particles && g_settings.action_effect_lighting);
  CHECK(!Settings_GraphicsPresetModified() && g_settings.reduced_motion);

  /* Reapplying a modified preset keeps its overrides in the single Custom slot. */
  CHECK(Settings_SetLong(preset, kGraphicsPreset_Enhanced) == kSettingChange_Applied);
  CHECK(Settings_SetLong(Settings_Find("hd_mode7"), 0) == kSettingChange_Applied);
  CHECK(Settings_SetLong(preset, kGraphicsPreset_Enhanced) == kSettingChange_Applied);
  CHECK(g_settings.hd_mode7 && !Settings_GraphicsPresetModified());
  CHECK(Settings_SetLong(preset, kGraphicsPreset_Custom) == kSettingChange_Applied);
  CHECK(!g_settings.hd_mode7 && g_settings.action_effect_particles);
  CHECK(Settings_Save(path));
  Settings_InitWithFile(path);
  CHECK(!g_settings.hd_mode7 && g_settings.graphics_preset == kGraphicsPreset_Custom);
  CHECK(!Settings_RestartPending());
  const int samples = g_settings.audio_samples;
  const SettingDesc *buffer = Settings_Find("audio_samples");
  CHECK(Settings_SetLong(buffer, samples / 2) == kSettingChange_RestartPending);
  CHECK(Settings_RestartPending() && !Settings_RelaunchPending());
  CHECK(Settings_SetLong(buffer, samples) == kSettingChange_RestartPending);
  CHECK(!Settings_RestartPending());
  CHECK(Settings_SetLong(buffer, samples / 2) == kSettingChange_RestartPending);
  const int api = g_settings.gpu_backend;
  g_settings.gpu_backend = api == 0 ? 1 : 0;
  Settings_BeginRuntimeSession();
  CHECK(Settings_RestartPending() && Settings_RelaunchPending());
  g_settings.gpu_backend = api;
  CHECK(!Settings_RestartPending());
  remove(path);
  Settings_Init();
}

static void TestEnvironmentalEffectsSetting(void) {
  const char *path = "actraiser-environmental-effects-test.ini";
  ClearSettingsEnv();
  Settings_Init();
  const SettingDesc *environment = Settings_Find("action_environmental_effects");
  CHECK(environment && environment->type == kSettingType_Bool &&
        environment->apply == kApply_Passive &&
        environment->category == kSettingCat_Graphics);
  if (!environment) return;
  CHECK(!Settings_IsDebugOnly(environment));
  CHECK(Settings_IsMenuVisible(environment));
  CHECK(Settings_SetLong(Settings_Find("graphics_preset"), kGraphicsPreset_Enhanced)
        == kSettingChange_Applied);
  CHECK(Settings_SetText(environment, "Off") == kSettingChange_Applied);
  CHECK(!g_settings.action_environmental_effects);
  CHECK(g_settings.action_effect_lighting && g_settings.action_effect_particles);
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "action_environmental_effects = Off"));
  Settings_InitWithFile(path);
  CHECK(!g_settings.action_environmental_effects);
  CHECK(Settings_Reset(environment) == kSettingChange_Applied);
  CHECK(g_settings.action_environmental_effects);
  Settings_ApplyRenderCapabilities(kRenderFeature_All & ~kRenderFeature_Effects);
  CHECK(!g_settings.action_environmental_effects);
  CHECK(!Settings_IsAvailable(environment));
  Settings_ApplyRenderCapabilities(kRenderFeature_All);
  CHECK(g_settings.action_environmental_effects);
  Test_SetEnv("AR_ACTION_ENVIRONMENTAL_EFFECTS", "0", 1);
  Settings_Init();
  CHECK(!g_settings.action_environmental_effects);
  ClearSettingsEnv();
  Settings_Init();
  remove(path);
}

static void TestSupportedAspectTransitions(void) {
  ClearSettingsEnv();
  Settings_Init();
  const char *ratios[] = {"4:3", "16:9", "16:10", "16:9", "4:3"};
  const char *pixels[] = {"Square pixels", "4:3 CRT"};
  for (unsigned p = 0; p < sizeof(pixels) / sizeof(pixels[0]); p++) {
    CHECK(Settings_SetText(Settings_Find("pixel_aspect"), pixels[p]) !=
          kSettingChange_Rejected);
    for (int diorama = 0; diorama <= 1; diorama++) {
      for (unsigned r = 0; r < sizeof(ratios) / sizeof(ratios[0]); r++) {
        CHECK(Settings_SetText(Settings_Find("extended_aspect"), ratios[r]) !=
              kSettingChange_Rejected);
        CHECK(!Settings_IgnoreAspectRatio());
        const int previous_mode = g_settings.display_mode;
        const ActRaiserDisplayGeometry geometry = DisplayGeometry_CalculateHorizontal(
            224, Settings_ExtendedAspectX(), Settings_ExtendedAspectY(),
            g_settings.pixel_aspect == kPixelAspect_Crt43, diorama);
        DisplayGeometry_SetHorizontal(geometry.render_extra, geometry.display_extra);
        Settings_ReconcileDisplayModeAfterGeometryChange(previous_mode);
        CHECK(Settings_VisibleWidth() == 256 + 2 * geometry.display_extra);
        CHECK(Settings_VisibleX0() == geometry.render_extra - geometry.display_extra);
        CHECK(Settings_VisibleX0() * 2 + Settings_VisibleWidth() ==
              256 + 2 * geometry.render_extra);
        if (!geometry.widescreen_active) {
          CHECK(g_settings.display_mode == kDisplayMode_43);
          continue;
        }
        Settings_SetDisplayMode(kDisplayMode_WideRaw);
        Settings_ReconcileDisplayModeAfterGeometryChange(kDisplayMode_WideRaw);
        CHECK(g_settings.display_mode == kDisplayMode_WideRaw);
        CHECK(Settings_VisibleWidth() == 256 + 2 * geometry.display_extra);
        Settings_SetDisplayMode(kDisplayMode_43);
        CHECK(Settings_VisibleWidth() == 256);
        CHECK(Settings_VisibleX0() == geometry.render_extra);
        Settings_SetDisplayMode(kDisplayMode_WideFull);
      }
    }
  }
}

static void TestPictureInPictureSettings(void) {
  const char *path = "settings-picture-in-picture-test.ini";
  ClearSettingsEnv();
  Settings_Init();
  const SettingDesc *corner = Settings_Find("picture_in_picture_corner");
  const SettingDesc *window = Settings_Find("picture_in_picture_window");
  const SettingDesc *fullscreen = Settings_Find("picture_in_picture_fullscreen");
  CHECK(corner && window && fullscreen);
  CHECK(corner->category == kSettingCat_Display);
  CHECK(window->category == kSettingCat_Display);
  CHECK(fullscreen->category == kSettingCat_Display);
  CHECK(Settings_IsMenuVisible(corner));
  CHECK(Settings_IsMenuVisible(window));
  CHECK(Settings_IsMenuVisible(fullscreen));
  CHECK(!Settings_IsAvailable(fullscreen));
#ifdef __ANDROID__
  CHECK(!Settings_IsAvailable(window));
#else
  CHECK(Settings_IsAvailable(window));
  CHECK(Settings_SetText(window, "On") == kSettingChange_Applied);
  CHECK(Settings_IsAvailable(fullscreen));
  CHECK(Settings_SetText(fullscreen, "On") == kSettingChange_Applied);
#endif
  static const char *const labels[] = {
    "Bottom right", "Bottom left", "Top right", "Top left",
  };
  for (int i = 0; i < kPictureInPictureCorner_Count; ++i) {
    CHECK(Settings_SetText(corner, labels[i]) != kSettingChange_Rejected);
    CHECK(g_settings.picture_in_picture_corner == i);
    CHECK(Settings_Save(path));
    CHECK(FileContains(path, labels[i]));
    Settings_InitWithFile(path);
    CHECK(g_settings.picture_in_picture_corner == i);
#ifndef __ANDROID__
    CHECK(g_settings.picture_in_picture_window);
    CHECK(g_settings.picture_in_picture_fullscreen);
#endif
  }
  CHECK(Settings_SetText(corner, "middle") == kSettingChange_Rejected);
  CHECK(g_settings.picture_in_picture_corner == kPictureInPicture_TopLeft);
  /* Files from older releases retain the original inset placement. Invalid
   * labels cannot silently select a different corner. */
  CHECK(WriteTextFile(path, "window_scale = 4\n"));
  Settings_InitWithFile(path);
  CHECK(g_settings.picture_in_picture_corner == kPictureInPicture_BottomRight);
  CHECK(!g_settings.picture_in_picture_window);
  CHECK(!g_settings.picture_in_picture_fullscreen);
  CHECK(WriteTextFile(path, "picture_in_picture_corner = middle\n"));
  Settings_InitWithFile(path);
  CHECK(g_settings.picture_in_picture_corner == kPictureInPicture_BottomRight);
  Test_SetEnv("AR_PICTURE_IN_PICTURE_CORNER", "Top right", 1);
  Settings_InitWithFile(path);
  CHECK(g_settings.picture_in_picture_corner == kPictureInPicture_TopRight);
  ClearSettingsEnv();
  remove(path);
}

static void TestVideoSettingAudit(void) {
  const char *legacy_path = "settings-video-legacy-test.ini";
  const char *saved_path = "settings-video-saved-test.ini";
  ClearSettingsEnv();
  DisplayGeometry_SetHorizontal(43, 43);
  Settings_Init();

  const SettingDesc *display = Settings_Find("display_mode");
  const SettingDesc *window_scale = Settings_Find("window_scale");
  const SettingDesc *resolution = Settings_Find("render_resolution");
  CHECK(Settings_IsMenuVisible(resolution));
  CHECK(g_settings.render_resolution == kRenderResolution_Native);
  CHECK(Settings_SetLong(resolution, kRenderResolution_720p) == kSettingChange_Applied);
  char preset[24];
  Settings_FormatValue(resolution, preset, sizeof(preset));
  CHECK(strcmp(preset, "720p") == 0);
  CHECK(!Settings_IsMenuVisible(window_scale));
  const SettingDesc *hd = Settings_Find("hd_replacements");
  const SettingDesc *stretch = Settings_Find("ignore_aspect_ratio");
  const SettingDesc *uncapped = Settings_Find("uncapped_framerate");
  const SettingDesc *show_fps = Settings_Find("show_fps");
  CHECK(display && window_scale && hd && stretch && uncapped && show_fps);
  CHECK(Settings_IsMenuVisible(show_fps));
  CHECK(Settings_IsAvailable(show_fps));

  CHECK(Settings_IsAvailable(display));
  DisplayGeometry_SetHorizontal(0, 0);
  CHECK(!Settings_IsAvailable(display));
  DisplayGeometry_SetHorizontal(43, 43);

  g_settings.window_mode = kWindowMode_Windowed;
  CHECK(Settings_IsAvailable(window_scale));
  g_settings.window_mode = kWindowMode_Borderless;
  CHECK(!Settings_IsAvailable(window_scale));
  g_settings.window_mode = kWindowMode_Windowed;

  Settings_SetHdReplacementsAvailable(false);
  CHECK(!Settings_IsAvailable(hd));
  Settings_SetHdReplacementsAvailable(true);
  CHECK(Settings_IsAvailable(hd));
  Settings_SetHdReplacementsAvailable(false);

  /* Rebuilding wide geometry must not reset the correction profile. */
  Settings_SetDisplayMode(kDisplayMode_WideRaw);
  const bool raw_sprites = g_settings.ws_sprites;
  Settings_ReconcileDisplayModeAfterGeometryChange(kDisplayMode_WideRaw);
  CHECK(g_settings.display_mode == kDisplayMode_WideRaw);
  CHECK(g_settings.ws_sprites == raw_sprites);
  g_settings.ws_sprites = true;
  g_settings.display_mode = kDisplayMode_Custom;
  Settings_ReconcileDisplayModeAfterGeometryChange(kDisplayMode_Custom);
  CHECK(g_settings.display_mode == kDisplayMode_Custom);
  CHECK(g_settings.ws_sprites);
  DisplayGeometry_SetHorizontal(0, 0);
  Settings_ReconcileDisplayModeAfterGeometryChange(kDisplayMode_Custom);
  CHECK(g_settings.display_mode == kDisplayMode_43);
  CHECK(!g_settings.ws_action && !g_settings.ws_sprites);
  DisplayGeometry_SetHorizontal(43, 43);
  Settings_ReconcileDisplayModeAfterGeometryChange(kDisplayMode_43);
  CHECK(g_settings.display_mode == kDisplayMode_WideFull);
  CHECK(g_settings.ws_action && g_settings.ws_sprites);

  /* Camera pose rows only affect their own active camera. */
  g_settings.diorama_mode = true;
  g_settings.diorama_camera_mode = kDioramaCam_Free;
  CHECK(Settings_IsAvailable(Settings_Find("diorama_tilt_x_mrad")));
  CHECK(!Settings_IsAvailable(Settings_Find("diorama_dyncam_baseline_tilt_x_mrad")));
  CHECK(!Settings_IsAvailable(Settings_Find("diorama_reactive_strength")));
  g_settings.diorama_camera_mode = kDioramaCam_Dynamic;
  CHECK(!Settings_IsAvailable(Settings_Find("diorama_tilt_x_mrad")));
  CHECK(Settings_IsAvailable(Settings_Find("diorama_dyncam_baseline_tilt_x_mrad")));
  CHECK(Settings_IsAvailable(Settings_Find("diorama_reactive_strength")));

  /* Town 3D availability mirrors the resolver's parent dependencies. */
  g_settings.sim3d_mode = true;
  g_settings.sim3d_separated_composite = true;
  g_settings.sim3d_ground_projection = true;
  g_settings.sim3d_object_billboards = true;
  g_settings.sim3d_virtual_height = true;
  g_settings.sim3d_shadows = true;
  g_settings.sim3d_soft_shadows = true;
  g_settings.sim3d_world_underlay = true;
  g_settings.sim3d_cloud_shroud = true;
  g_settings.sim3d_cull_haze = true;
  g_settings.sim3d_camera_mode = kSimCam_Dynamic;
#if AR_SIM3D_TERRAIN_ELEVATION
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_landscape_height_pct")));
#else
  CHECK(!Settings_IsAvailable(Settings_Find("sim3d_landscape_height_pct")));
#endif
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_reactive_strength")));
  g_settings.reduced_motion = true;
  CHECK(!Settings_IsAvailable(Settings_Find("diorama_reactive_strength")));
  CHECK(!Settings_IsAvailable(Settings_Find("sim3d_reactive_strength")));
  CHECK(!strcmp(Settings_UnavailableHelpKey(Settings_Find("sim3d_reactive_strength")),
                "overlay.needs.motion"));
  CHECK(Settings_CameraReactivity(80) == 0);
  g_settings.reduced_motion = false;
  CHECK(Settings_CameraReactivity(80) == 80);
  CHECK(!Settings_IsAvailable(Settings_Find("sim3d_tilt_x_mrad")));
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_soft_shadows")));
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_cloud_falloff_px")));

  g_settings.sim3d_camera_mode = kSimCam_Free;
  CHECK(!Settings_IsAvailable(Settings_Find("sim3d_reactive_strength")));
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_tilt_x_mrad")));
  g_settings.sim3d_object_billboards = false;
  CHECK(!Settings_IsAvailable(Settings_Find("sim3d_virtual_height")));
  CHECK(!Settings_IsAvailable(Settings_Find("sim3d_shadows")));
  g_settings.sim3d_object_billboards = true;
  g_settings.sim3d_shadows = false;
  CHECK(!Settings_IsAvailable(Settings_Find("sim3d_soft_shadows")));
  g_settings.sim3d_shadows = true;
  g_settings.sim3d_world_underlay = false;
  CHECK(!Settings_IsAvailable(Settings_Find("sim3d_cloud_shroud")));
  CHECK(!Settings_IsAvailable(Settings_Find("sim3d_cull_haze_pct")));
  g_settings.sim3d_world_navigation = true;
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_cull_haze")));
  CHECK(Settings_IsAvailable(Settings_Find("sim3d_underlay_haze_pct")));
  g_settings.sim3d_separated_composite = false;
  CHECK(!Settings_IsAvailable(Settings_Find("sim3d_ground_projection")));
  CHECK(!Settings_IsAvailable(Settings_Find("sim3d_camera_mode")));

  /* Old generated files carried both keys. False aliases must not override a
   * modern ratio/mode, while true aliases still migrate to the replacement. */
  CHECK(WriteTextFile(legacy_path, "extended_aspect = 16:10\n"
                                   "ignore_aspect_ratio = Off\n"
                                   "refresh_mode = Limit\n"
                                   "uncapped_framerate = Off\n"));
  Settings_InitWithFile(legacy_path);
  CHECK(g_settings.extended_aspect == kScreenAspect_1610);
  CHECK(!Settings_IgnoreAspectRatio());
  CHECK(g_settings.refresh_mode == kRefreshMode_Limit);

  CHECK(WriteTextFile(legacy_path, "ignore_aspect_ratio = On\n"
                                   "uncapped_framerate = On\n"));
  Settings_InitWithFile(legacy_path);
  CHECK(g_settings.extended_aspect == kScreenAspect_Stretch);
  CHECK(Settings_IgnoreAspectRatio());
  DisplayGeometry_SetOutputSize(720, 800, false);
  CHECK(!Settings_IgnoreAspectRatio() && g_settings.extended_aspect == kScreenAspect_Stretch);
  CHECK(!Settings_ExtendedAspectX() && !Settings_ExtendedAspectY());
  DisplayGeometry_SetOutputSize(2560, 1080, false);
  CHECK(Settings_IgnoreAspectRatio());
  CHECK(g_settings.refresh_mode == kRefreshMode_Uncapped);
  g_settings.show_fps = true;
  g_settings.performance_overlay = 2;
  CHECK(Settings_Save(saved_path));
  CHECK(!FileContains(saved_path, "ignore_aspect_ratio ="));
  CHECK(!FileContains(saved_path, "uncapped_framerate ="));
  CHECK(FileContains(saved_path, "show_fps = On"));
  CHECK(FileContains(saved_path, "performance_overlay = Detailed"));
  Settings_InitWithFile(saved_path);
  CHECK(g_settings.show_fps);
  CHECK(g_settings.performance_overlay == 2);

  CHECK(WriteTextFile(legacy_path, "refresh_mode = Uncapped\n"
                                   "show_fps = On\n"));
  Settings_InitWithFile(legacy_path);
  CHECK(g_settings.refresh_mode == kRefreshMode_Uncapped);
  CHECK(g_settings.show_fps);

  CHECK(WriteTextFile(legacy_path, "refresh_mode = Unlimited\n"));
  Settings_InitWithFile(legacy_path);
  CHECK(g_settings.refresh_mode == kRefreshMode_Unlimited);

  remove(legacy_path);
  remove(saved_path);
}

/* A diagnostic run must not mutate the player's configuration. Settings were not
 * covered by the replay protection that already refuses to persist SRAM, and the
 * gap was real: with Dynamic Cam the diorama camera drifts its own baseline
 * during a long replay and the dirty-flush wrote that drift into settings.ini
 * (observed 2026-07-27, diorama_dyncam_baseline_distance_x100 294 -> 330). */
static void TestPersistenceCanBeDisabled(void) {
  const char *path = "settings_persistence_probe.ini";
  remove(path);

  /* Disabled: reports success (the caller's intent is satisfied) but writes
   * nothing at all — not even an empty or temporary file. */
  Settings_SetPersistenceEnabled(false);
  CHECK(Settings_Save(path));
  FILE *probe = fopen(path, "r");
  CHECK(probe == NULL);
  if (probe) fclose(probe);

  /* Re-enabled: saving works exactly as before, so the guard cannot strand a
   * normal run with unsaveable settings. */
  Settings_SetPersistenceEnabled(true);
  CHECK(Settings_Save(path));
  probe = fopen(path, "r");
  CHECK(probe != NULL);
  if (probe) fclose(probe);
  remove(path);
}

static void TestLocalizationPreferences(void) {
  ClearSettingsEnv();
  Settings_Init();
  CHECK(g_settings.localization_content == 0);
  CHECK(g_settings.localization_presentation == 0);
  CHECK(g_settings.localization_font_scale_percent == 140);
  CHECK(g_settings.localization_font_sampling == 0);
  CHECK(g_settings.localization_font_pixelation == 2);
  CHECK(g_settings.localization_font_pixel_size == 2);
  CHECK(g_settings.interface_language == 0);
  const SettingDesc *interface = Settings_Find("interface_language");
  CHECK(interface && Settings_IsMenuVisible(interface));
  CHECK(interface->category == kSettingCat_Interface);
  CHECK(Settings_SetText(interface, "ja") == kSettingChange_Applied);
  CHECK(g_settings.localization_content == 0);
  CHECK(g_settings.localization_presentation == 0);
  CHECK(Settings_Save("actraiser-interface-language-test.ini"));
  CHECK(FileContains("actraiser-interface-language-test.ini", "interface_language = ja"));
  CHECK(FileContains("actraiser-interface-language-test.ini", "localization_content = Native US"));
  Settings_InitWithFile("actraiser-interface-language-test.ini");
  CHECK(g_settings.interface_language == 3);
  CHECK(g_settings.localization_content == 0);
  CHECK(g_settings.localization_presentation == 0);
  CHECK(Settings_SetText(interface, "日本語") == kSettingChange_Rejected);
  remove("actraiser-interface-language-test.ini");
  Settings_Init();
  const SettingDesc *source = Settings_Find("localization_content");
  const SettingDesc *mode = Settings_Find("localization_presentation");
  const SettingDesc *size = Settings_Find("localization_font_scale_percent");
  const SettingDesc *pixel = Settings_Find("localization_font_pixel_size");
  CHECK(source && Settings_IsMenuVisible(source));
  CHECK(size && !size->available());
  CHECK(Settings_SetText(mode, "Enhanced") == kSettingChange_Applied);
  CHECK(size->available());
  CHECK(Settings_SetLong(size, 103) == kSettingChange_Applied);
  CHECK(g_settings.localization_font_scale_percent == 100);
  CHECK(Settings_SetLong(size, 200) == kSettingChange_Applied);
  CHECK(g_settings.localization_font_scale_percent == 140);
  CHECK(Settings_SetLong(size, 1) == kSettingChange_Applied);
  CHECK(g_settings.localization_font_scale_percent == 80);
  CHECK(Settings_SetLong(pixel, 7) == kSettingChange_Applied);
  CHECK(g_settings.localization_font_pixel_size == 6);
  CHECK(Settings_SetText(Settings_Find("localization_font_pixelation"), "None") ==
        kSettingChange_Applied);
  CHECK(!pixel->available());
  CHECK(Settings_IsMenuVisible(source));

  Test_SetEnv("AR_LOCALIZATION_PACK", "/synthetic/pack.ini", 1);
  Settings_Init();
  CHECK(g_settings.localization_content == 1);
  CHECK(g_settings.localization_presentation == 1);
  Test_SetEnv("AR_LOCALIZATION_PRESENTATION", "Native", 1);
  Settings_Init();
  CHECK(g_settings.localization_content == 1);
  CHECK(g_settings.localization_presentation == 1);
  CHECK(!mode->available());
  CHECK(Settings_SetText(mode, "Native") == kSettingChange_Unchanged);
  CHECK(Settings_SetText(source, "Native US") == kSettingChange_Applied);
  CHECK(mode->available());
  CHECK(Settings_SetText(mode, "Native") == kSettingChange_Applied);
  ClearSettingsEnv();
  Test_SetEnv("AR_LOCALIZATION_PRESENTATION", "Enhanced", 1);
  Test_SetEnv("AR_LOCALIZATION_CONTENT", "Native US", 1);
  Test_SetEnv("AR_LOCALIZATION_FONT_SAMPLING", "Smooth", 1);
  Test_SetEnv("AR_LOCALIZATION_FONT_PIXELATION", "Low resolution", 1);
  Test_SetEnv("AR_LOCALIZATION_FONT_SCALE_PERCENT", "103", 1);
  Settings_Init();
  CHECK(g_settings.localization_content == 0);
  CHECK(g_settings.localization_presentation == 1);
  CHECK(g_settings.localization_font_sampling == 1);
  CHECK(g_settings.localization_font_pixelation == 1);
  CHECK(g_settings.localization_font_scale_percent == 100);
  ClearSettingsEnv();
}

static void TestLocalizationPackIdentity(void) {
  ClearSettingsEnv();
  SettingsLocalizationPack packs[2] = {
      {.id = "community.stellar",
       .name = "Stellar English",
       .locale = "en-US",
       .manifest = "game-assets/languages/packs/community.stellar/pack.ini"},
      {.id = "community.excellent",
       .name = "Excellent English",
       .locale = "en-US",
       .manifest = "game-assets/languages/packs/community.excellent/pack.ini"},
  };
  CHECK(Settings_SetLocalizationPacks(packs, 2));
  Settings_Init();
  const SettingDesc *source = Settings_Find("localization_content");
  CHECK(Settings_Maximum(source) == 3);
  CHECK(Settings_IsMenuVisible(source)); /* Visible with Native rendering. */
  CHECK(Settings_SetText(source, "community.stellar") == kSettingChange_Applied);
  CHECK(g_settings.localization_content == 3);
  CHECK(g_settings.localization_presentation == 1);
  const SettingDesc *mode = Settings_Find("localization_presentation");
  CHECK(!mode->available());
  CHECK(Settings_SetLong(mode, 0) == kSettingChange_Unchanged);
  CHECK(strstr(Settings_LocalizationPackPath(3), "community.stellar"));
  char text[512];
  Settings_FormatValue(source, text, sizeof(text));
  CHECK(strstr(text, "Stellar English") && strstr(text, "en-US"));
  source->serialize(text, sizeof(text), source->field);
  CHECK(!strcmp(text, "community.stellar"));
  /* Rename/reorder the package: the persistent key still chooses its ID. */
  snprintf(packs[0].name, sizeof(packs[0].name), "A Stellar English");
  CHECK(Settings_SetLocalizationPacks(packs, 2));
  Settings_Init();
  CHECK(Settings_SetText(source, text) == kSettingChange_Applied);
  CHECK(g_settings.localization_content == 2);
  CHECK(strstr(Settings_LocalizationPackPath(2), "community.stellar"));
  CHECK(Settings_SetText(source, "community.missing") == kSettingChange_Rejected);
  CHECK(g_settings.localization_content == 2);
  snprintf(packs[1].id, sizeof(packs[1].id), "COMMUNITY.STELLAR");
  CHECK(!Settings_SetLocalizationPacks(packs, 2));
  CHECK(Settings_Maximum(source) == 3);
  CHECK(Settings_SetLocalizationPacks(NULL, 0));
  Settings_Init();
  CHECK(Settings_Maximum(source) == 1);
}

/* Development-only inventory from the compiled descriptor registry, so host
 * localization audits never need a second C-preprocessor/parser in a script. */
static void PrintJsonString(const char *text) {
  putchar('"');
  for (const unsigned char *p = (const unsigned char *)(text ? text : ""); *p; ++p) {
    if (*p == '"' || *p == '\\')
      printf("\\%c", *p);
    else if (*p < 32)
      printf("\\u%04x", *p);
    else
      putchar(*p);
  }
  putchar('"');
}
static void DumpInterfaceInventory(void) {
  puts("[");
  for (int i = 0; i < g_setting_desc_count; ++i) {
    const SettingDesc *desc = &g_setting_descs[i];
    if (i) puts(",");
    printf("{\"key\":");
    PrintJsonString(desc->key);
    printf(",\"label\":");
    PrintJsonString(desc->label);
    printf(",\"help\":");
    PrintJsonString(desc->tooltip);
    printf(",\"debug\":%s,\"values\":[", Settings_IsDebugOnly(desc) ? "true" : "false");
    for (int j = 0; j < desc->enum_count; ++j) {
      if (j) putchar(',');
      PrintJsonString(desc->enum_labels[j]);
    }
    printf("]}");
  }
  puts("\n]");
}

static void TestRememberTownPreference(void) {
  const char *path = "actraiser-settings-town-bookmark-test.ini";
  ClearSettingsEnv();
  Settings_Init();
  const SettingDesc *remember = Settings_Find("remember_last_town");
  CHECK(g_settings.remember_last_town && Settings_IsAvailable(remember));
  CHECK(Settings_SetLong(remember, 0) == kSettingChange_Applied);
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "remember_last_town = Off"));
  Settings_InitWithFile(path);
  CHECK(!g_settings.remember_last_town);
  Test_SetEnv("AR_REMEMBER_LAST_TOWN", "1", 1);
  Settings_InitWithFile(path);
  CHECK(g_settings.remember_last_town);
  ClearSettingsEnv();
  Settings_InitWithFile(path);
  CHECK(!g_settings.remember_last_town);
  CHECK(Settings_Reset(remember) == kSettingChange_Applied);
  /* No GPU or enhanced-rendering prerequisite: native Mode 7 supports it. */
  Settings_ApplyRenderCapabilities(0);
  CHECK(g_settings.remember_last_town && Settings_IsAvailable(remember));
  Settings_ApplyRenderCapabilities(kRenderFeature_All);
  remove(path);
}

static void TestHardwareCapabilities(void) {
  ClearSettingsEnv();
  Settings_Init();
  const SettingDesc *town = Settings_Find("sim3d_mode");
  const SettingDesc *crt = Settings_Find("crt_enabled");
  CHECK(Settings_SetLong(town, 1) != kSettingChange_Rejected);
  CHECK(Settings_SetLong(crt, 1) != kSettingChange_Rejected);
  Settings_ApplyRenderCapabilities(kRenderFeature_All & ~kRenderFeature_Depth &
                                   ~kRenderFeature_Crt);
  CHECK(!g_settings.sim3d_mode && !g_settings.crt_enabled);
  CHECK(!Settings_IsAvailable(town) && !Settings_IsAvailable(crt));
  CHECK(Settings_HardwareUnavailableReason(town) != NULL);
  CHECK(!Settings_IsAvailable(Settings_Find("crt_curvature_x100")));
  CHECK(Settings_SetLong(town, 1) == kSettingChange_Rejected);
  CHECK(Settings_SetText(crt, "On") == kSettingChange_Rejected);
  CHECK(!Settings_RenderCapabilitiesRetained(0));
  CHECK(Settings_RenderCapabilitiesRetained(kRenderFeature_All));
  Settings_SetPersistenceEnabled(true);
  const char *path = "actraiser-settings-hardware-test.ini";
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "sim3d_mode = On"));
  CHECK(FileContains(path, "crt_enabled = On"));
  remove(path);
  /* A later boot on capable hardware restores the requested configuration. */
  Settings_ApplyRenderCapabilities(kRenderFeature_All);
  CHECK(g_settings.sim3d_mode && g_settings.crt_enabled);
  CHECK(Settings_HardwareUnavailableReason(town) == NULL);
  Settings_ApplyRenderCapabilities(kRenderFeature_All & ~kRenderFeature_Crt);
  (void)Settings_SetLong(crt, 0); /* explicit user change clears the saved intent */
  Settings_ApplyRenderCapabilities(kRenderFeature_All);
  CHECK(!g_settings.crt_enabled);
  Settings_ApplyRenderCapabilities(0);
  Settings_Init(); /* fresh boot loads intent without stale hardware gating */
  CHECK(Settings_HardwareUnavailableReason(town) == NULL);
  CHECK(Settings_SetLong(town, 1) != kSettingChange_Rejected);
}

/* The Graphics API row exists only where there is something to choose, never
 * offers a backend the build cannot create, and persists by label without
 * discarding a choice another platform made. */
static void TestGpuBackendChoice(void) {
  ClearSettingsEnv();
  Settings_Init();
  const SettingDesc *api = Settings_Find("gpu_backend");
  CHECK(api && api->type == kSettingType_Enum && api->apply == kApply_Restart &&
        api->category == kSettingCat_Display && api->defval == kGpuBackend_Automatic &&
        api->value_available);
  if (!api) return;
  CHECK(g_settings.gpu_backend == kGpuBackend_Automatic);

  /* Nothing published (tests, tools): only Automatic, so no row. */
  CHECK(!Settings_IsMenuVisible(api));
  /* One compiled backend is what Automatic already selects. */
  Settings_SetGpuBackendsOffered((1u << kGpuBackend_Automatic) | (1u << kGpuBackend_Metal));
  CHECK(!Settings_IsMenuVisible(api));
  CHECK(!Settings_ValueAvailable(api, kGpuBackend_Metal));

  /* Windows: Direct3D 12 and Vulkan. */
  Settings_SetGpuBackendsOffered((1u << kGpuBackend_Direct3D12) | (1u << kGpuBackend_Vulkan));
  CHECK(Settings_IsMenuVisible(api));
  CHECK(Settings_ValueAvailable(api, kGpuBackend_Automatic));
  CHECK(Settings_ValueAvailable(api, kGpuBackend_Direct3D12));
  CHECK(Settings_ValueAvailable(api, kGpuBackend_Vulkan));
  CHECK(!Settings_ValueAvailable(api, kGpuBackend_Metal));
  CHECK(!Settings_ValueAvailable(api, -1));
  CHECK(!Settings_ValueAvailable(api, kGpuBackend_Count));

  CHECK(Settings_SetText(api, "Vulkan") == kSettingChange_RestartPending);
  CHECK(g_settings.gpu_backend == kGpuBackend_Vulkan);
  Settings_SetPersistenceEnabled(true);
  const char *path = "actraiser-settings-gpu-backend-test.ini";
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "gpu_backend = Vulkan"));
  remove(path);
  /* Not offered here, but kept: renderer creation treats it as Automatic. */
  CHECK(Settings_SetText(api, "Metal") == kSettingChange_RestartPending);
  CHECK(g_settings.gpu_backend == kGpuBackend_Metal);
  CHECK(Settings_SetText(api, "OpenGL") == kSettingChange_Rejected);

  Settings_SetGpuBackendActive(kGpuBackend_Count);
  CHECK(Settings_GpuBackendActive() == kGpuBackend_Automatic);
  Settings_SetGpuBackendActive(kGpuBackend_Vulkan);
  CHECK(Settings_GpuBackendActive() == kGpuBackend_Vulkan);
  Settings_SetGpuBackendActive(kGpuBackend_Automatic);
  Settings_SetGpuBackendsOffered(0);
  CHECK(!Settings_IsMenuVisible(api));
  Settings_Init();
}

static void TestGpuFramesInFlight(void) {
  ClearSettingsEnv();
  Settings_Init();
  const SettingDesc *frames = Settings_Find("gpu_frames_in_flight");
  CHECK(frames && frames->type == kSettingType_Enum && frames->apply == kApply_Callback &&
        frames->category == kSettingCat_Display);
  if (!frames) return;
  CHECK(g_settings.gpu_frames_in_flight == kGpuFramesInFlightAuto);
  CHECK(!Settings_IsMenuVisible(frames));
  Settings_SetGpuBackendActive(kGpuBackend_Metal);
  CHECK(Settings_IsMenuVisible(frames));
  CHECK(Settings_SetText(frames, "3") == kSettingChange_Applied);
  CHECK(g_settings.gpu_frames_in_flight == 3);
  Settings_SetPersistenceEnabled(true);
  const char *path = "actraiser-settings-gpu-frames-test.ini";
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "gpu_frames_in_flight = 3"));
  CHECK(Settings_Reset(frames) == kSettingChange_Applied);
  CHECK(g_settings.gpu_frames_in_flight == kGpuFramesInFlightAuto);
  CHECK(Settings_Load(path));
  CHECK(g_settings.gpu_frames_in_flight == 3);
  remove(path);
  Settings_SetGpuBackendActive(kGpuBackend_Automatic);
  Settings_Init();
}

static void TestVsyncRefreshRates(void) {
  ClearSettingsEnv();
  Settings_Init();
  const SettingDesc *rate = Settings_Find("vsync_refresh_hz");
  CHECK(rate && !Settings_IsMenuVisible(rate));
  if (!rate) return;

  const int single_rate[] = {60, 60};
  Settings_SetVsyncRefreshRates(single_rate, 2);
  CHECK(!Settings_IsMenuVisible(rate));

  const int multiple_rates[] = {120, 60, 96, 120, 0, -1};
  Settings_SetVsyncRefreshRates(multiple_rates, 6);
  CHECK(Settings_IsMenuVisible(rate));
  CHECK(Settings_ValueAvailable(rate, 0));
  CHECK(Settings_ValueAvailable(rate, 60));
  CHECK(Settings_ValueAvailable(rate, 96));
  CHECK(Settings_ValueAvailable(rate, 120));
  CHECK(!Settings_ValueAvailable(rate, 90));
  CHECK(Settings_SetText(rate, "120") == kSettingChange_Applied);
  CHECK(g_settings.vsync_refresh_hz == 120);

  const SettingDesc *refresh = Settings_Find("refresh_mode");
  const SettingDesc *limit = Settings_Find("frame_limit_fps");
  CHECK(!Settings_IsMenuVisible(limit));
  CHECK(Settings_SetLong(refresh, kRefreshMode_Limit) == kSettingChange_Applied);
  CHECK(Settings_IsMenuVisible(limit));
  CHECK(!Settings_IsMenuVisible(rate));
  CHECK(Settings_SetLong(refresh, kRefreshMode_Vsync) == kSettingChange_Applied);
  CHECK(!Settings_IsMenuVisible(limit));
  CHECK(Settings_IsMenuVisible(rate));
  Settings_SetVsyncRefreshRates(single_rate, 2);
  CHECK(!Settings_IsMenuVisible(rate));
  CHECK(g_settings.vsync_refresh_hz == 120);

  Settings_SetPersistenceEnabled(true);
  const char *path = "actraiser-settings-vsync-refresh-test.ini";
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "vsync_refresh_hz = 120"));
  remove(path);
  CHECK(Settings_SetText(rate, "Auto") == kSettingChange_Applied);
  CHECK(g_settings.vsync_refresh_hz == 0);
  Settings_SetVsyncRefreshRates(NULL, 0);
  Settings_Init();
}

static void TestRandomizerDraftEdits(void) {
  ClearSettingsEnv();
  Settings_Init();
  Settings_SetChangeObserver(NULL);
  static uint8_t rom[0x100000];
  CHECK(Randomizer_Init(rom, sizeof(rom)));
  CHECK(Randomizer_CanEditDraft());
  /* Staging is independent of menu visibility and the master enable switch. */
  const SettingDesc *seed = Settings_Find("rando_seed");
  CHECK(!Settings_IsAvailable(seed));
  CHECK(Settings_SetText(seed, "12345") == kSettingChange_Applied);
  CHECK(Settings_SetLong(Settings_Find("rando_enable"), 1) == kSettingChange_Applied);
  CHECK(Randomizer_LastSummary()->applied);
  CHECK(Randomizer_LastSummary()->seed == 12345);
  CHECK(Settings_SetLong(seed, 54321) == kSettingChange_Applied);
  CHECK(Randomizer_LastSummary()->seed == 54321);
  CHECK(Settings_SetLong(Settings_Find("rando_enemy_hp"), 250) == kSettingChange_Applied);
  CHECK(Randomizer_AppliedStatScale().hp_percent == 250);
  CHECK(Settings_SetText(Settings_Find("rando_enemy_atk"), "175") == kSettingChange_Applied);
  CHECK(Randomizer_AppliedStatScale().attack_percent == 175);

  RandomizerConfig campaign = Randomizer_CurrentConfig();
  CHECK(Randomizer_BindCampaign(&campaign));
  CHECK(!Randomizer_CanEditDraft());
  for (int i = 0; i < g_setting_desc_count; i++) {
    const SettingDesc *desc = &g_setting_descs[i];
    if (!Settings_IsRandomizer(desc) || desc->type == kSettingType_Action) continue;
    long before = 0, after = 0;
    CHECK(Settings_GetLong(desc, &before));
    CHECK(Settings_SetLong(desc, before) == kSettingChange_Rejected);
    CHECK(Settings_SetLong(desc, before == desc->minval ? desc->maxval : desc->minval) ==
          kSettingChange_Rejected);
    CHECK(Settings_SetText(desc, "1") == kSettingChange_Rejected);
    CHECK(Settings_Reset(desc) == kSettingChange_Rejected);
    CHECK(Settings_GetLong(desc, &after) && after == before);
  }
  CHECK(Randomizer_LastSummary()->seed == 54321);
  CHECK(Randomizer_AppliedStatScale().hp_percent == 250);
  Randomizer_ReleaseCampaign();
  CHECK(Randomizer_CanEditDraft());
  CHECK(Settings_Reset(Settings_Find("rando_enemy_hp")) == kSettingChange_Applied);
  CHECK(Randomizer_AppliedStatScale().hp_percent == 100);
  CHECK(Settings_SetLong(Settings_Find("rando_enable"), 0) == kSettingChange_Applied);
  CHECK(!Randomizer_LastSummary()->applied);
  CHECK(Randomizer_AppliedStatScale().attack_percent == 100);
}

typedef struct RushSettingsTestHost {
  bool locked, reject;
  unsigned calls, roster;
  bool shuffle;
  uint32_t seed;
} RushSettingsTestHost;
static bool RushSettingsCanChange(void *context) {
  return !((RushSettingsTestHost *)context)->locked;
}
static bool RushSettingsPrepare(void *context, unsigned roster, bool shuffle, uint32_t seed) {
  RushSettingsTestHost *host = context;
  ++host->calls;
  if (host->reject) return false;
  host->roster = roster;
  host->shuffle = shuffle;
  host->seed = seed;
  return true;
}
static void TestDeathHeimSettings(void) {
  Settings_SetDeathHeimHost(NULL);
  ClearSettingsEnv();
  Settings_Init();
  const SettingDesc *roster = Settings_Find("death_heim_roster");
  const SettingDesc *shuffle = Settings_Find("death_heim_shuffle_order");
  const SettingDesc *seed = Settings_Find("death_heim_seed");
  CHECK(roster && shuffle && seed);
  CHECK(!g_settings.death_heim_roster && !g_settings.death_heim_shuffle_order &&
        g_settings.death_heim_seed == 1);
  CHECK(roster->category == kSettingCat_Enhancements && !Settings_IsDebugOnly(roster));
  CHECK(roster->game_change_kind == kSettingGameChange_QualityOfLife);
  CHECK(shuffle->category == kSettingCat_RandoBosses && seed->category == kSettingCat_RandoBosses);
  CHECK(!strcmp(Settings_CategoryName(kSettingCat_RandoBosses), "Bosses"));
  CHECK(Settings_IsDebugOnly(shuffle) && Settings_IsDebugOnly(seed));
  CHECK(Settings_IsMenuVisible(roster) && !Settings_IsMenuVisible(shuffle) &&
        !Settings_IsMenuVisible(seed));
  g_settings.show_debug_settings = true;
  CHECK(Settings_IsMenuVisible(shuffle) && Settings_IsMenuVisible(seed));
  CHECK(!g_settings.rando_enable && Settings_IsAvailable(shuffle) && Settings_IsAvailable(seed));
  CHECK(!Settings_IsRandomizer(shuffle) && !Settings_IsRandomizer(seed));
  CHECK(Settings_SetText(roster, "act1") == kSettingChange_Applied);
  CHECK(Settings_SetText(roster, "extended") == kSettingChange_Applied);
  CHECK(Settings_SetText(roster, "mixed") == kSettingChange_Rejected);
  RushSettingsTestHost host = {0};
  const SettingsDeathHeimHost callbacks = {.context = &host,
      .can_change = RushSettingsCanChange, .prepare = RushSettingsPrepare};
  Settings_SetDeathHeimHost(&callbacks);
  CHECK(Settings_SetLong(shuffle, 1) == kSettingChange_Applied);
  CHECK(host.calls == 1 && host.roster == 2 && host.shuffle && host.seed == 1);
  host.reject = true;
  CHECK(Settings_SetLong(seed, 1234) == kSettingChange_Rejected);
  CHECK(g_settings.death_heim_seed == 1 && host.seed == 1);
  host.reject = false;
  host.locked = true;
  const unsigned before = host.calls;
  CHECK(Settings_SetText(roster, "standard") == kSettingChange_Rejected);
  CHECK(Settings_Reset(shuffle) == kSettingChange_Rejected);
  CHECK(host.calls == before && g_settings.death_heim_roster == 2);
  host.locked = false;
  CHECK(Settings_SetLong(seed, 1234) == kSettingChange_Applied);
  Settings_SetDeathHeimHost(NULL);
  const char *path = "actraiser-death-heim-settings-test.ini";
  CHECK(Settings_Save(path));
  Settings_InitWithFile(path);
  CHECK(g_settings.death_heim_roster == 2 && g_settings.death_heim_shuffle_order &&
        g_settings.death_heim_seed == 1234);
  remove(path);
}

static void TestAutoBootPreservesDisplayPreferences(void) {
  const char *path = "actraiser-settings-auto-boot-test.ini";
  ClearSettingsEnv();
  Settings_SetChangeObserver(NULL);
  CHECK(WriteTextFile(path, "extended_aspect = Auto\n"
                            "display_mode = Widescreen full\n"));
  DisplayGeometry_SetHorizontal(0, 0); /* No renderer/drawable at boot. */
  DisplayGeometry_SetAutoVerticalBudget(0);
  Settings_InitWithFile(path);
  Settings_FinalizeDisplayMode();
  CHECK(g_settings.display_mode == kDisplayMode_WideFull);
  CHECK(g_settings.ws_sprites && g_settings.ws_margin_objects &&
        g_settings.ws_margin_activation);
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "display_mode = Widescreen full"));
  CHECK(FileContains(path, "ws_sprites = On"));

  /* The first square/wide budgets must not overwrite retained preferences. */
  for (int wide = 0; wide < 2; ++wide) {
    DisplayGeometry_SetHorizontal(wide ? 43 : 0, wide ? 43 : 0);
    DisplayGeometry_SetAutoVerticalBudget(wide ? 0 : 37);
    Settings_ReconcileDisplayModeAfterGeometryChange(kDisplayMode_WideFull);
    CHECK(g_settings.display_mode == kDisplayMode_WideFull);
    CHECK(g_settings.ws_sprites && g_settings.ws_margin_objects);
  }

  CHECK(WriteTextFile(path, "extended_aspect = 4:3\n"
                            "display_mode = 4:3 authentic\n"));
  Test_SetEnv("AR_EXTENDED_ASPECT_RATIO", "Auto", 1);
  DisplayGeometry_SetHorizontal(0, 0);
  Settings_InitWithFile(path);
  Settings_FinalizeDisplayMode();
  CHECK(g_settings.extended_aspect == kScreenAspect_Auto);
  CHECK(g_settings.display_mode == kDisplayMode_43);
  for (int wide = 0; wide < 2; ++wide) {
    DisplayGeometry_SetHorizontal(wide ? 43 : 0, wide ? 43 : 0);
    DisplayGeometry_SetAutoVerticalBudget(wide ? 0 : 37);
    Settings_ReconcileDisplayModeAfterGeometryChange(kDisplayMode_43);
    CHECK(g_settings.display_mode == kDisplayMode_43);
    CHECK(!g_settings.ws_sprites && !g_settings.ws_margin_objects &&
          !g_settings.ws_margin_activation);
  }
  ClearSettingsEnv();
  /* CUSTOM has no preset row in settings.ini. Do not infer 4:3 from a missing
   * drawable and then save a preset that clears these flags on the next boot. */
  CHECK(WriteTextFile(path, "extended_aspect = Auto\n"
                            "ws_sprites = Off\n"
                            "ws_margin_objects = On\n"));
  DisplayGeometry_SetAutoVerticalBudget(0);
  DisplayGeometry_SetHorizontal(0, 0);
  Settings_InitWithFile(path);
  Settings_FinalizeDisplayMode();
  CHECK(g_settings.display_mode == kDisplayMode_Custom);
  CHECK(!g_settings.ws_sprites && g_settings.ws_margin_objects);
  CHECK(Settings_Save(path));
  CHECK(!FileContains(path, "display_mode ="));
  remove(path);
}

static void TestLegacyLowEndSetting(void) {
  const char *path = "actraiser-settings-low-end-test.ini";
  ClearSettingsEnv();
  Settings_ClearConfigLayer();
  const int previous_render_extra = g_ws_extra;
  const int previous_display_extra = g_ws_display_extra;
  DisplayGeometry_SetHorizontal(43, 43);
  CHECK(WriteTextFile(path, "low_end = On\n"));
  Settings_InitWithFile(path);
  Settings_FinalizeDisplayMode();
  CHECK(g_settings.render_resolution == kRenderResolution_Native);
  CHECK(g_settings.crt_resolution == kCrtResolution_MatchGame);
  CHECK(g_settings.hd_mode7);
  CHECK(!Settings_IsMenuVisible(Settings_Find("low_end")));
  const SettingDesc *display_mode = Settings_Find("display_mode");
  CHECK(Settings_SetLong(display_mode, kDisplayMode_43) == kSettingChange_Applied);
  CHECK(!g_settings.hd_mode7);
  CHECK(Settings_Save(path));
  CHECK(!FileContains(path, "low_end ="));
  CHECK(!FileContains(path, "render_resolution ="));
  CHECK(!FileContains(path, "hd_mode7 ="));
  CHECK(Settings_SetLong(display_mode, kDisplayMode_WideFull) == kSettingChange_Applied);
  CHECK(g_settings.hd_mode7);

  CHECK(WriteTextFile(path, "display_mode = 4:3 authentic\n"
                            "low_end = Auto\n"
                            "render_resolution = 720p\n"
                            "crt_resolution = 1080p\n"
                            "hd_mode7 = On\n"
                            "refresh_mode = Unlimited\n"));
  Settings_InitWithFile(path);
  Settings_FinalizeDisplayMode();
  CHECK(g_settings.render_resolution == kRenderResolution_720p);
  CHECK(g_settings.crt_resolution == kCrtResolution_Native + kRenderResolution_1080p);
  CHECK(g_settings.hd_mode7);
  CHECK(g_settings.refresh_mode == kRefreshMode_Unlimited);
  CHECK(Settings_SetLong(display_mode, kDisplayMode_WideFull) == kSettingChange_Applied);
  CHECK(Settings_SetLong(display_mode, kDisplayMode_43) == kSettingChange_Applied);
  CHECK(g_settings.hd_mode7);
  CHECK(Settings_Save(path));
  CHECK(FileContains(path, "render_resolution = 720p"));
  CHECK(FileContains(path, "crt_resolution = 1080p"));
  CHECK(FileContains(path, "hd_mode7 = On"));

  CHECK(WriteTextFile(path, "display_mode = 4:3 authentic\nlow_end = Off\n"));
  Settings_InitWithFile(path);
  Settings_FinalizeDisplayMode();
  CHECK(g_settings.render_resolution == kRenderResolution_Native);
  CHECK(!g_settings.hd_mode7);

  CHECK(WriteTextFile(path, "extended_aspect = Off\nlow_end = Off\n"));
  DisplayGeometry_SetHorizontal(0, 0);
  Settings_InitWithFile(path);
  Settings_FinalizeDisplayMode();
  CHECK(g_settings.display_mode == kDisplayMode_43);
  CHECK(!g_settings.hd_mode7);
  DisplayGeometry_SetHorizontal(previous_render_extra, previous_display_extra);
  remove(path);
}

static void TestDiagnosticControls(void) {
  ClearSettingsEnv();
  const char *path = "actraiser-diagnostic-controls-test.ini";
  CHECK(WriteTextFile(path,
      "diorama_mode = On\ndiorama_layer_bg1 = Off\ndiorama_layer_obj = Off\n"
      "diorama_margin_fix = Off\ngpu_interp_enabled = On\n"
      "gpu_interp_source_rate = Test 30 -> 60 Hz\nshow_debug_settings = Off\n"));
  Settings_InitWithFile(path);
  g_settings.input_bind_page = kInputClass_Gamepad;
  const char *keys[] = {
    "diorama_layer_bg1", "diorama_layer_bg2", "diorama_layer_obj", "diorama_layer_bg3",
    "diorama_margin_fix", "gpu_interp_source_rate", "take_snapshot", "bind_pad_savestate",
  };
  const SettingDesc *debug = Settings_Find("show_debug_settings");
  for (int pass = 0; pass < 3; ++pass) {
    const bool enabled = pass == 1;
    CHECK(Settings_SetLong(debug, enabled) >= kSettingChange_Unchanged);
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
      const SettingDesc *desc = Settings_Find(keys[i]);
      CHECK(desc && Settings_IsDebugOnly(desc));
      CHECK(Settings_IsMenuVisible(desc) == enabled);
    }
    CHECK(!Settings_IsMenuVisible(Settings_Find("bind_pad_loadstate")));
    CHECK(Settings_IsMenuVisible(Settings_Find("gpu_interp_enabled")));
    CHECK(Settings_IsMenuVisible(Settings_Find("diorama_skybox")));
    CHECK(Settings_IsMenuVisible(Settings_Find("diorama_hud_flat")));
    CHECK(Settings_IsMenuVisible(Settings_Find("bind_pad_render_compare")));
    CHECK(Settings_DioramaLayerVisible(g_settings.diorama_layer_obj) == !enabled);
    CHECK(Settings_DioramaMarginFix() == !enabled);
    CHECK(Settings_InterpolationSourceRate() ==
          (enabled ? kInterpolationSource_Test30 : kInterpolationSource_Native));
  }
  CHECK(Settings_Save(path));
  Settings_InitWithFile(path);
  CHECK(!g_settings.show_debug_settings && !g_settings.diorama_layer_bg1);
  CHECK(!g_settings.diorama_margin_fix && g_settings.gpu_interp_source_rate == kInterpolationSource_Test30);
  CHECK(Settings_SetLong(Settings_Find("graphics_preset"), kGraphicsPreset_Ultra) >= kSettingChange_Unchanged);
  CHECK(Settings_SetLong(Settings_Find("diorama_layer_obj"), 0) == kSettingChange_Applied);
  CHECK(!Settings_GraphicsPresetModified());
  CHECK(Settings_SetLong(debug, 1) == kSettingChange_Applied);
  CHECK(Settings_GraphicsPresetModified());
  remove(path);
}

static void TestCompletionSettings(void) {
  ClearSettingsEnv();
  Settings_Init();
  CHECK(Settings_Find("death_heim_final_battle")==NULL);
  const char *keys[]={"death_heim_completion_world","death_heim_completion_waves",
    "death_heim_completion_pixel_water","death_heim_completion_clouds",
    "death_heim_completion_light_shafts","death_heim_completion_cherubs",
    "death_heim_completion_feathers","death_heim_completion_platform_details",
    "death_heim_completion_rim_light","death_heim_completion_sun_glints"};
  for (unsigned i=0;i<sizeof(keys)/sizeof(keys[0]);i++) {
    const SettingDesc *desc=Settings_Find(keys[i]);
    CHECK(desc && desc->category==kSettingCat_Presentation && desc->type==kSettingType_Bool);
    CHECK(!Settings_IsDebugOnly(desc));
    CHECK(*(bool *)desc->field && !Settings_IsAvailable(desc));
    for (int debug = 0; debug < 2; debug++) {
      g_settings.show_debug_settings = debug != 0;
      CHECK(Settings_IsMenuVisible(desc) == (i == 0));
    }
  }
  g_settings.show_debug_settings = false;
  CHECK(!Settings_IsMenuVisible(Settings_Find("diorama_layer_bg2")));
  g_settings.diorama_mode = true;
  CHECK(!Settings_IsMenuVisible(Settings_Find("diorama_layer_bg2")));
  g_settings.sim3d_mode=g_settings.sim3d_world_navigation=false;
  for (int skybox = kDioramaSky_Off; skybox < kDioramaSky_Count; skybox++) {
    g_settings.diorama_skybox = skybox;
    for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
      CHECK(Settings_IsAvailable(Settings_Find(keys[i])));
      CHECK(Settings_IsMenuVisible(Settings_Find(keys[i])));
    }
    CHECK(g_settings.diorama_skybox == skybox);
  }
  g_settings.diorama_skybox = kDioramaSky_Off;
  CHECK(Settings_SetLong(Settings_Find(keys[6]),0)==kSettingChange_Applied);
  CHECK(Settings_SetLong(Settings_Find(keys[9]),0)==kSettingChange_Applied);
  const char *path="actraiser-completion-settings-test.ini";
  CHECK(WriteTextFile(path, "diorama_mode = On\n"
                            "diorama_layer_backdrop = Off\n"
                            "death_heim_final_battle = On\n"
                            "action_environmental_effects = Off\n"
                            "diorama_skybox = Off\n"
                            "death_heim_completion_feathers = Off\n"
                            "death_heim_completion_sun_glints = Off\n"));
  Settings_InitWithFile(path);
  for (unsigned i = 0; i < sizeof(keys)/sizeof(keys[0]); i++) {
    long value = -1;
    CHECK(Settings_GetLong(Settings_Find(keys[i]), &value));
    CHECK(value == (i != 6 && i != 9));
  }
  CHECK(Settings_Save(path));
  CHECK(!FileContains(path,"death_heim_final_battle"));
  CHECK(!FileContains(path,"diorama_layer_backdrop"));
  CHECK(FileContains(path,"diorama_skybox = Plane\n"));
  Settings_InitWithFile(path);
  CHECK(g_settings.death_heim_completion_world && !g_settings.death_heim_completion_feathers);
  CHECK(!g_settings.action_environmental_effects); /* Retired flag cannot override the master. */
  CHECK(!g_settings.death_heim_completion_sun_glints);
  CHECK(!g_settings.sim3d_mode && !g_settings.sim3d_world_navigation);
  CHECK(g_settings.diorama_skybox == kDioramaSky_Off);
  CHECK(!Settings_Find("diorama_layer_backdrop") && Settings_DioramaUsesBackdrop());
  const SettingDesc *background = Settings_Find("diorama_skybox");
  CHECK(Settings_SetText(background, "Skybox only") == kSettingChange_Applied);
  CHECK(!Settings_DioramaUsesBackdrop());
  CHECK(Settings_SetText(background, "Skybox") == kSettingChange_Unchanged);
  CHECK(Settings_SetText(background, "Plane") == kSettingChange_Applied);
  CHECK(Settings_DioramaUsesBackdrop());
  CHECK(Settings_SetLong(Settings_Find(keys[0]),0)==kSettingChange_Applied);
  CHECK(!Settings_IsAvailable(Settings_Find(keys[1])));
  remove(path);
}

static void TestAr2MasterSetting(void) {
  Settings_Init();
  const SettingDesc *desc = Settings_Find("ar2_master");
  CHECK(desc && desc->category == kSettingCat_Enhancements);
  CHECK(desc->apply == kApply_Passive && !g_settings.ar2_master);
  Settings_SetAr2MasterAvailable(false);
  CHECK(!Settings_IsAvailable(desc));
  CHECK(!Settings_IsMenuVisible(desc));
  g_settings.show_debug_settings = true;
  CHECK(!Settings_IsMenuVisible(desc));
  g_settings.show_debug_settings = false;
  Settings_SetAr2MasterAvailable(true);
  CHECK(Settings_IsAvailable(desc) && Settings_IsMenuVisible(desc));
  CHECK(Settings_SetLong(desc, 1) == kSettingChange_Applied);
  CHECK(g_settings.ar2_master);
  CHECK(Settings_SetLong(desc, 0) == kSettingChange_Applied);
  CHECK(!g_settings.ar2_master);
  Settings_SetAr2MasterAvailable(false);
  CHECK(!Settings_IsMenuVisible(desc));
}

static void TestImportedLevelSettings(void) {
  const char *keys[] = {"retry_imported_level", "return_imported_world"};
  for (unsigned i = 0; i < sizeof(keys) / sizeof(*keys); ++i) {
    const SettingDesc *desc = Settings_Find(keys[i]);
    CHECK(desc && desc->type == kSettingType_Action && desc->category == kSettingCat_Extras);
    Settings_SetImportedLevelActive(false);
    CHECK(!Settings_IsAvailable(desc) && !Settings_IsMenuVisible(desc));
    Settings_SetImportedLevelActive(true);
    CHECK(Settings_IsAvailable(desc) && Settings_IsMenuVisible(desc));
  }
  Settings_SetImportedLevelActive(false);
}

static void TestSceneAntiAliasingBootPreference(void) {
  const char *path = "actraiser-aa-settings-test.ini";
  FILE *file = fopen(path, "w");
  CHECK(file != NULL);
  if (!file) return;
  fputs("scene_antialiasing = SMAA\n", file);
  fclose(file);
  const bool shaders_active = g_gpu_shaders_active;
  g_gpu_shaders_active = false;
  Settings_InitWithFile(path);
  CHECK(g_settings.scene_antialiasing == kSceneAntiAliasing_Smaa);
  g_gpu_shaders_active = shaders_active;
  remove(path);
}

int main(int argc, char **argv) {
  if (argc == 2 && !strcmp(argv[1], "--dump-ui-catalog")) {
    DumpInterfaceInventory();
    return 0;
  }
  TestAr2MasterSetting();
  TestImportedLevelSettings();
  TestLocalizationPackIdentity();
  TestLocalizationPreferences();
  TestPersistenceCanBeDisabled();
  TestUserDataFile();
  TestRimLightAvailabilityFollowsBlendSupport();
  TestEffectAvailabilityFollowsRendererSupport();
  TestGraphicsPresets();
  TestEnvironmentalEffectsSetting();
  TestAction3DMode();
  TestScalePercentToOutput();
  TestDefaultsAndMetadata();
  TestRememberTownPreference();
  TestConnectedWorldDefaults();
  TestDiagnosticControls();
  TestCompletionSettings();
  TestLegacyLowEndSetting();
  TestVideoSettingAudit();
  TestSceneAntiAliasingBootPreference();
  TestPictureInPictureSettings();
  TestSupportedAspectTransitions();
  TestSim3DEnvironmentLabels();
  TestDisabledTownBillboards();
  TestLandscapeHeightDefaultAndPersistence();
  TestFogDefaultsAndPersistence();
  TestDeferredSettingsSnapshot();
  TestSettingsWriterRecovery();
  TestSessionWindowMode();
  TestConfigSettingsEnvironmentPrecedence();
  TestLegacySeedEncodings();
  TestMutationApi();
  TestDisplayModeCycle();
  TestCategoryReset();
  TestCheatsCanBeStagedOutsideTheirRuntimeMode();
  TestNoWideBudget();
  TestAutoBootPreservesDisplayPreferences();
  TestInputBindings();
  TestInputBindingHints();
  TestButtonPrompts();
  TestRumbleEvents();
  TestRumbleOutput();
  TestInputHintDeviceRetention();
  TestTwinStickBindings();
  TestAnalogAngelInput();
  TestStickDeadzoneCompatibility();
  TestSteamDeckInputPolicy();
  TestHardwareCapabilities();
  TestGpuBackendChoice();
  TestGpuFramesInFlight();
  TestVsyncRefreshRates();
  TestRandomizerDraftEdits();
  TestDeathHeimSettings();
  ClearSettingsEnv();
  Settings_SetChangeObserver(NULL);
  Settings_SetActionObserver(NULL);
  if (s_failures) {
    fprintf(stderr, "settings tests: %d failure(s)\n", s_failures);
    return 1;
  }
  fprintf(stderr, "settings tests: pass\n");
  return 0;
}
