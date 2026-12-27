#include "sim/sim3d/sim3d.h"
#include "sim/sim3d/sim3d_camera_limits.h"
#include "actraiser_game.h"
#include "app/settings.h"
#include "app/user_data_dir.h"
#include "support/test_assert.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

Settings g_settings;
uint8 g_ram[kActRaiserWramSize];
static int settings_writes;
static SimRenderFeatureMask requested_features = kSimFeature_All;
uint64_t HostClock_Milliseconds(void) { return 1000; }
SimRenderFeatureMask Sim3D_ImplementedFeatures(void) { return kSimFeature_All; }
SimRenderFeatureMask Settings_Sim3DRequestedFeatures(void) { return requested_features; }
const SettingDesc *Settings_Find(const char *key) {
  (void)key;
  settings_writes++;
  return NULL;
}
SettingChangeResult Settings_Reset(const SettingDesc *desc) {
  (void)desc;
  settings_writes++;
  return kSettingChange_Applied;
}
bool Settings_SaveDeferred(const char *path) {
  (void)path;
  settings_writes++;
  return true;
}
char *UserDataFile(char *buf, size_t size, const char *leaf) {
  (void)size;
  (void)leaf;
  return buf;
}

/* Emulate the owner's captured scene publication; camera controls themselves
 * must never sample mutable WRAM or producer metadata. */
static void PublishScene(void) {
  const bool town = ActRaiser_IsSimulationTown(g_ram[kActRaiserWram_MapGroup],
      g_ram[kActRaiserWram_CurrentMap]);
  const bool world = g_settings.sim3d_world_navigation &&
      g_ram[kActRaiserWram_MapGroup] == kActRaiserMapGroup_NonAction &&
      g_ram[kActRaiserWram_CurrentMap] == kActRaiserNonActionMap_WorldMap;
  const SimFrameData scene = {
    .view = town && g_settings.sim3d_mode ? kSimView_Enhanced :
        world ? kSimView_WorldNavigation : kSimView_None,
    .effective_features = requested_features,
  };
  Sim3DCamera_SetPresentationScene(&scene);
}

static void TestTownZoomFromVisiblePose(void) {
  g_settings.sim3d_mode = true;
  PublishScene();
  g_ram[kActRaiserWram_CurrentMap] = kActRaiserNonActionMap_Fillmore;
  PublishScene();
  for (int mode = kSimCam_Free; mode <= kSimCam_Dynamic; ++mode) {
    g_settings.sim3d_camera_mode = mode;
    g_settings.sim3d_distance_x100 = g_settings.sim3d_dyncam_baseline_distance_x100 = 2000;
    int *distance = mode == kSimCam_Free ? &g_settings.sim3d_distance_x100
                                         : &g_settings.sim3d_dyncam_baseline_distance_x100;
    const int *other = mode == kSimCam_Free ? &g_settings.sim3d_dyncam_baseline_distance_x100
                                            : &g_settings.sim3d_distance_x100;
    Sim3DCameraPresentationState state;
    assert(Sim3DCamera_ControlsAvailable(true));
    Sim3DCamera_CapturePresentationState(&state);
    assert(state.distance_x100 == 450 && *distance == 2000);
    Sim3DCamera_Adjust(0, 0, -.25f); /* Even a partial wheel step must be visible. */
    Sim3DCamera_CapturePresentationState(&state);
    assert(state.distance_x100 == 425 && *distance == 425 && *other == 2000);
    Sim3DCamera_Adjust(0, 0, 100);
    assert(*distance == 450); /* No hidden travel past the rendered ceiling. */
    Sim3DCamera_Adjust(0, 0, -.25f);
    assert(*distance == 425);
    Sim3DCamera_Adjust(0, 0, -100);
    assert(*distance == 200);
    Sim3DCamera_Adjust(0, 0, .25f);
    assert(*distance == 225); /* Reversing at the near limit works too. */
    *distance = 0;
    Sim3DCamera_CapturePresentationState(&state);
    assert(state.distance_x100 == 0); /* Keep auto-fit's existing meaning. */
    Sim3DCamera_Adjust(0, 0, -.25f);
    assert(*distance > 200 && *distance < 247);
    /* Flat-underlay users retain their larger inspection range. */
    requested_features &= ~kSimFeature_GlobeUnderlay;
    PublishScene();
    *distance = 550;
    Sim3DCamera_CapturePresentationState(&state);
    assert(state.distance_x100 == 550);
    Sim3DCamera_Adjust(0, 0, -.25f);
    assert(*distance == 525);
    Sim3DCamera_Adjust(0, 0, 100);
    assert(*distance == 2000);
    requested_features = kSimFeature_All;
    PublishScene();
    /* Navigation keeps its own native-scale baseline and wider zoom range. */
    g_ram[kActRaiserWram_CurrentMap] = kActRaiserNonActionMap_WorldMap;
    PublishScene();
    Sim3DCamera_CapturePresentationState(&state);
    assert(state.distance_x100 == 0);
    Sim3DCamera_Adjust(0, 0, 100);
    Sim3DCamera_CapturePresentationState(&state);
    assert(state.distance_x100 == 2000 && *distance == 2000);
    g_ram[kActRaiserWram_CurrentMap] = kActRaiserNonActionMap_Fillmore;
    PublishScene();
    Sim3DCamera_CapturePresentationState(&state);
    assert(state.distance_x100 == 450 && *distance == 2000);
    Sim3DCamera_Adjust(0, 0, -.25f);
    assert(*distance == 425);
  }
}

static float CapturedTownYaw(void) {
  Sim3DCameraPresentationState state;
  Sim3DCamera_CapturePresentationState(&state);
  return state.yaw_mrad / 1000.0f + (state.mode == kSimCam_Dynamic ? state.orbit_yaw : 0);
}

static void ResetTownOrbit(void) {
  g_settings.sim3d_camera_mode = kSimCam_Free;
  Sim3DCamera_UpdateDynamic(.1f, false);
}

static void TestTownRotationFromVisiblePose(void) {
  const float limit = kSim3DConnectedCameraYawMaximumMrad / 1000.0f;
  g_settings.sim3d_mode = true;
  PublishScene();
  g_ram[kActRaiserWram_CurrentMap] = kActRaiserNonActionMap_Fillmore;
  PublishScene();
  requested_features = kSimFeature_All;
  PublishScene();
  for (int mode = kSimCam_Free; mode <= kSimCam_Dynamic; ++mode) {
    for (int sign = -1; sign <= 1; sign += 2) {
      ResetTownOrbit();
      g_settings.sim3d_camera_mode = mode;
      g_settings.sim3d_tilt_y_mrad = g_settings.sim3d_dyncam_baseline_tilt_y_mrad = sign * 700;
      const Settings saved = g_settings;
      assert(fabsf(CapturedTownYaw() - sign * limit) < .00001f);
      assert(!memcmp(&saved, &g_settings, sizeof(saved))); /* Capture is not a save migration. */
      Sim3DCamera_Adjust(-sign * .05f, 0, 0);
      assert(fabsf(CapturedTownYaw() - sign * (limit - .05f)) < .00001f);
      Sim3DCamera_Adjust(sign * 100, 0, 0);
      assert(fabsf(CapturedTownYaw() - sign * limit) < .00001f);
      Sim3DCamera_Adjust(-sign * .05f, 0, 0);
      assert(fabsf(CapturedTownYaw() - sign * (limit - .05f)) < .00001f);
      if (mode == kSimCam_Dynamic) {
        assert(g_settings.sim3d_dyncam_baseline_tilt_y_mrad == sign * 700);
        Sim3DCamera_UpdateDynamic(.035f, false);
        const float returned = sign * CapturedTownYaw();
        assert(returned > limit - .05f && returned < limit);
      }
    }
  }
  /* Reduced motion suppresses the angel's movement response while the
   * player's manual orbit still returns to the center of Fillmore. */
  ResetTownOrbit();
  g_settings.sim3d_camera_mode = kSimCam_Dynamic;
  g_settings.sim3d_dyncam_baseline_tilt_y_mrad = 0;
  g_settings.sim3d_reactive_strength = 70;
  g_settings.reduced_motion = true;
  Sim3DCamera_Adjust(.1f, 0, 0);
  const float held_yaw = CapturedTownYaw();
  assert(held_yaw > .09f);
  Sim3DCameraFrame reduced;
  Sim3DCamera_CaptureFrame(&reduced, 0);
  assert(reduced.reactive_strength == 0);
  assert(Sim3DCamera_UpdateDynamic(.035f, false));
  assert(CapturedTownYaw() > 0 && CapturedTownYaw() < held_yaw);
  g_settings.reduced_motion = false;
  Sim3DCamera_CaptureFrame(&reduced, 0);
  assert(reduced.reactive_strength == 70);

  /* Enabling the globe while an ordinary dynamic orbit is held must clamp
   * both the captured view and the next input/return animation immediately. */
  for (int sign = -1; sign <= 1; sign += 2) {
    for (int release = 0; release < 2; ++release) {
      ResetTownOrbit();
      g_settings.sim3d_camera_mode = kSimCam_Dynamic;
      g_settings.sim3d_dyncam_baseline_tilt_y_mrad = 0;
      requested_features &= ~kSimFeature_GlobeUnderlay;
      PublishScene();
      Sim3DCamera_Adjust(sign * 100, 0, 0);
      assert(fabsf(CapturedTownYaw() - sign * .7f) < .00001f);
      requested_features = kSimFeature_All;
      PublishScene();
      assert(fabsf(CapturedTownYaw() - sign * limit) < .00001f);
      float yaw;
      Sim3DCamera_GetDynamicOrbit(&yaw, NULL);
      assert(fabsf(yaw - sign * limit) < .00001f);
      if (release) {
        assert(Sim3DCamera_UpdateDynamic(.035f, false));
        assert(sign * CapturedTownYaw() > 0 && sign * CapturedTownYaw() < limit);
      } else {
        Sim3DCamera_Adjust(-sign * .05f, 0, 0);
        assert(fabsf(CapturedTownYaw() - sign * (limit - .05f)) < .00001f);
      }
    }
  }
  ResetTownOrbit();
  /* Ordinary SIM retains its wider inspection range and saved pose. */
  requested_features &= ~kSimFeature_GlobeUnderlay;
  PublishScene();
  g_settings.sim3d_tilt_y_mrad = 650;
  assert(fabsf(CapturedTownYaw() - .65f) < .00001f);
  Sim3DCamera_Adjust(.05f, 0, 0);
  assert(g_settings.sim3d_tilt_y_mrad == 700);
  requested_features = kSimFeature_All;
  PublishScene();
}

static void TestCaptureUsesAngelRecord(void) {
  g_settings.sim3d_camera_mode = kSimCam_Dynamic;
  g_settings.sim3d_reactive_strength = 70;
  g_ram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_Aitos;
  PublishScene();
  Sim3DCameraFrame frame;
  Sim3DCamera_CaptureFrame(&frame, 30);
  assert(frame.motion.lean_yaw == 0 && !frame.motion.event_hit);
  g_ram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_NonAction;
  PublishScene();
  g_ram[kActRaiserWram_CurrentMap] = kActRaiserNonActionMap_Fillmore;
  PublishScene();
  ActRaiser_WriteWram16(kActRaiserWram_PlayerVelocityX, INT16_MAX);
  ActRaiser_WriteWram16(kActRaiserWram_SimAngelRecord + 0x1a, 2);
  ActRaiser_WriteWram16(kActRaiserWram_SimAngelRecord + 0x1c, (uint16_t)-3);
  g_ram[kActRaiserWram_AngelCurrentHp] = 8;
  PublishScene();
  Sim3DCamera_CaptureFrame(&frame, 1);
  /* Manual mode/orbit are filled by the owner, never by the producer. */
  assert(frame.mode == 0 && frame.orbit_yaw == 0 && frame.reactive_strength == 70);
  assert(frame.motion.lean_yaw > .1f && frame.motion.lean_yaw < .3f);
  assert(frame.motion.lean_pitch < 0 && !frame.motion.event_hit);
  const float lean = frame.motion.lean_yaw;
  g_ram[kActRaiserWram_AngelCurrentHp] = 7;
  PublishScene();
  Sim3DCamera_CaptureFrame(&frame, 0);
  assert(frame.motion.event_hit && frame.motion.lean_yaw == lean);
  Sim3DCamera_CaptureFrame(&frame, 0);
  assert(!frame.motion.event_hit);
  g_ram[kActRaiserWram_CurrentMap] = kActRaiserNonActionMap_WorldMap;
  PublishScene();
  ActRaiser_WriteWram16(kActRaiserWram_SimAngelRecord + 0x1a, INT16_MAX);
  Sim3DCamera_CaptureFrame(&frame, 60);
  assert(frame.motion.lean_yaw == 0 && frame.motion.lean_pitch == 0);
  g_ram[kActRaiserWram_CurrentMap] = kActRaiserNonActionMap_Fillmore;
  PublishScene();
  ActRaiser_WriteWram16(kActRaiserWram_SimAngelRecord + 0x1a, 2);
  g_ram[kActRaiserWram_AngelCurrentHp] = 1;
  PublishScene();
  Sim3DCamera_CaptureFrame(&frame, 0);
  assert(!frame.motion.event_hit && frame.motion.lean_yaw == lean);
}

static void TestControlsUseCapturedScene(void) {
  const SimFrameData scene = {.view = kSimView_Enhanced,
      .effective_features = kSimFeature_All};
  Sim3DCamera_SetPresentationScene(&scene);
  g_settings.sim3d_camera_mode = kSimCam_Free;
  g_settings.sim3d_distance_x100 = 400;
  /* The producer may already be changing scenes. Controls must continue to
   * describe the displayed town until the owner installs its next endpoint. */
  g_ram[kActRaiserWram_CurrentMap] = kActRaiserNonActionMap_WorldMap;
  Sim3DCameraPresentationState state;
  Sim3DCamera_CapturePresentationState(&state);
  assert(state.distance_x100 == 400 && Sim3DCamera_ControlsAvailable(true));
  Sim3DCamera_Adjust(0, 0, 100);
  Sim3DCamera_CapturePresentationState(&state);
  assert(state.distance_x100 == 450);
  Sim3DCamera_SetPresentationScene(NULL);
  assert(!Sim3DCamera_ControlsAvailable(true));
}

static void TestWorldDiveOwnsCamera(void) {
  SimFrameData scene = {.view = kSimView_WorldNavigation};
  const Settings saved = g_settings;
  for (int imported = 0; imported <= 1; ++imported) {
    scene.world_travel.imported = imported;
    Sim3DCamera_SetPresentationScene(&scene);
    assert(Sim3DCamera_ControlsAvailable(true));
    Sim3DCamera_Adjust(.4f, -.2f, 3);
    Sim3DCamera_SetDragging(true);

    scene.world_navigation.transition_request = imported ? 0 : 1;
    scene.world_travel.transition = imported;
    Sim3DCamera_SetPresentationScene(&scene);
    assert(!Sim3DCamera_ControlsAvailable(true) && !Sim3DCamera_IsDragging());
    Sim3DCamera_SetDragging(true);
    Sim3DCamera_Adjust(.4f, -.2f, 3);
    assert(!Sim3DCamera_IsDragging() && !Sim3DCamera_UpdateDynamic(.1f, true));
    Sim3DCameraPresentationState state;
    Sim3DCamera_CapturePresentationState(&state);
    assert(state.distance_x100 == 0 && state.orbit_pitch == 0 && state.orbit_yaw == 0);

    scene.world_navigation.transition_request = 0;
    scene.world_travel.transition = false;
    Sim3DCamera_SetPresentationScene(&scene);
    Sim3DCamera_CapturePresentationState(&state);
    assert(Sim3DCamera_ControlsAvailable(true) && state.distance_x100 == 0);
  }
  assert(!memcmp(&saved, &g_settings, sizeof(saved)));
}

int main(void) {
  g_settings.sim3d_world_navigation = true;
  PublishScene();
  g_settings.sim3d_camera_mode = kSimCam_Free;
  g_settings.sim3d_tilt_x_mrad = -575;
  g_settings.sim3d_distance_x100 = 300;
  g_settings.sim3d_dyncam_baseline_tilt_x_mrad = -575;
  g_settings.sim3d_dyncam_baseline_distance_x100 = 300;
  g_ram[kActRaiserWram_CurrentMap] = kActRaiserNonActionMap_WorldMap;
  PublishScene();
  assert(Sim3DCamera_ControlsAvailable(true)); /* Independent town master. */
  assert(!Sim3DCamera_ControlsAvailable(false));
  const Settings original = g_settings;
  Sim3DCameraPresentationState state;
  Sim3DCamera_CapturePresentationState(&state);
  assert(state.orbit_yaw == 0 && state.orbit_pitch == 0 && state.distance_x100 == 0);
  g_settings.sim3d_distance_x100 = 550;
  g_settings.sim3d_dyncam_baseline_distance_x100 = 450;
  Sim3DCamera_CapturePresentationState(&state);
  assert(state.distance_x100 == 0); /* Town zoom must not shrink the world. */
  g_settings = original;
  Sim3DCamera_Adjust(3.5f, 20, 2);
  Sim3DCamera_CapturePresentationState(&state);
  assert(state.orbit_yaw < -2.7f && state.orbit_yaw > -3.14f);
  assert(fabsf(state.orbit_pitch - 1.57079632679f) < .00001f);
  assert(state.distance_x100 == 447);
  const float held = state.orbit_yaw;
  assert(!Sim3DCamera_UpdateDynamic(.1f, true)); /* Holding a pose needs no re-aim animation. */
  Sim3DCamera_CapturePresentationState(&state);
  assert(state.orbit_yaw == held);
  assert(Sim3DCamera_UpdateDynamic(.1f, false));
  Sim3DCamera_CapturePresentationState(&state);
  assert(fabsf(state.orbit_yaw) < fabsf(held));
  Sim3DCamera_Adjust(NAN, 0, 0);
  Sim3DCamera_Adjust(0, 0, 100);
  Sim3DCamera_CapturePresentationState(&state);
  assert(isfinite(state.orbit_yaw) && state.distance_x100 == 2000);
  Sim3DCamera_Adjust(0, 0, -100);
  Sim3DCamera_CapturePresentationState(&state);
  assert(state.distance_x100 == 200);
  Sim3DCamera_Reset();
  Sim3DCamera_CapturePresentationState(&state);
  assert(state.orbit_yaw == 0 && state.orbit_pitch == 0 && state.distance_x100 == 0);
  Sim3DCamera_FlushSettingsIfDirty();
  assert(settings_writes == 0 && !memcmp(&g_settings, &original, sizeof(original)));
  /* The radial camera is always centered. Held-neutral input and zoom alone
   * must not start a redundant centering animation or request extra redraws. */
  assert(!Sim3DCamera_UpdateDynamic(2, true));
  Sim3DCamera_CapturePresentationState(&state);
  assert(state.orbit_yaw == 0);
  Sim3DCamera_Adjust(6.28318530718f, 0, 0);
  assert(!Sim3DCamera_UpdateDynamic(.1f, true));
  Sim3DCamera_CapturePresentationState(&state);
  assert(fabsf(state.orbit_yaw) < .00001f);
  assert(!Sim3DCamera_UpdateDynamic(NAN, false));
  assert(!Sim3DCamera_UpdateDynamic(-1, false));
  Sim3DCamera_Reset();
  Sim3DCamera_Adjust(.8f, -.4f, 0);
  Sim3DCamera_UpdateDynamic(.6f, false);
  Sim3DCamera_CapturePresentationState(&state);
  const float single_step_yaw = state.orbit_yaw, single_step_pitch = state.orbit_pitch;
  Sim3DCamera_Reset();
  Sim3DCamera_Adjust(.8f, -.4f, 0);
  for (int i = 0; i < 60; i++)
    Sim3DCamera_UpdateDynamic(.01f, false);
  Sim3DCamera_CapturePresentationState(&state);
  assert(fabsf(single_step_yaw - state.orbit_yaw) < .000001f);
  assert(fabsf(single_step_pitch - state.orbit_pitch) < .000001f);
  Sim3DCamera_Reset();
  Sim3DCamera_Adjust(0, 0, .5f);
  assert(!Sim3DCamera_UpdateDynamic(2, false));
  Sim3DCamera_CapturePresentationState(&state);
  assert(state.orbit_yaw == 0 && state.orbit_pitch == 0 && state.distance_x100 == 297);
  Sim3DCamera_Adjust(0, 0, 1);
  assert(!Sim3DCamera_UpdateDynamic(2, false));
  Sim3DCamera_CapturePresentationState(&state);
  assert(state.distance_x100 == 397);
  Sim3DCamera_Adjust(0, 0, -1.5f);
  Sim3DCamera_UpdateDynamic(10, false);
  Sim3DCamera_CapturePresentationState(&state);
  assert(state.orbit_yaw == 0 && state.orbit_pitch == 0 && state.distance_x100 == 0);
  /* Leave/re-enter and master Off/On must not leak the globe's pose or zoom
   * into a town, action room, or a later navigation visit. */
  for (int mode = kSimCam_Free; mode <= kSimCam_Dynamic; mode++) {
    g_settings.sim3d_camera_mode = mode;
    Sim3DCamera_Adjust(1, -.4f, 4);
    Sim3DCamera_UpdateDynamic(2, true);
    g_ram[kActRaiserWram_CurrentMap] = kActRaiserNonActionMap_Fillmore;
    PublishScene();
    Sim3DCamera_CapturePresentationState(&state);
    assert(state.orbit_yaw == 0 && state.orbit_pitch == 0 && state.distance_x100 == 300);
    assert(!Sim3DCamera_ControlsAvailable(true));
    g_settings.sim3d_mode = 1;
    PublishScene();
    assert(Sim3DCamera_ControlsAvailable(true));
    g_ram[kActRaiserWram_CurrentMap] = kActRaiserNonActionMap_WorldMap;
    PublishScene();
    Sim3DCamera_CapturePresentationState(&state);
    assert(state.orbit_yaw == 0 && state.distance_x100 == 0);
    Sim3DCamera_Adjust(.5f, .3f, 1);
    g_settings.sim3d_world_navigation = false;
    PublishScene();
    assert(!Sim3DCamera_ControlsAvailable(true));
    Sim3DCamera_CapturePresentationState(&state);
    g_settings.sim3d_world_navigation = true;
    PublishScene();
    Sim3DCamera_CapturePresentationState(&state);
    assert(state.orbit_yaw == 0 && state.distance_x100 == 0);
    g_settings.sim3d_mode = 0;
    PublishScene();
  }
  assert(settings_writes == 0);
  TestTownZoomFromVisiblePose();
  TestTownRotationFromVisiblePose();
  TestCaptureUsesAngelRecord();
  TestControlsUseCapturedScene();
  TestWorldDiveOwnsCamera();
  puts("sim3d_camera_test: PASS");
  return 0;
}
