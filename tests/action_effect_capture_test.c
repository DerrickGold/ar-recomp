#include "action/action_effect_capture.h"

#include "support/test_assert.h"
#include <stdio.h>
#include <string.h>

#include "action/action_effect_clock.h"
#include "actraiser_game.h"
#include "dev/action_object_snapshot_capture.h"
#include "app/settings.h"
#include "diorama/diorama_layer_order.h"
#include "diorama/diorama_layer_manifest.h"
#include "action/action_trunk.h"
#include "present/frame_timing.h"
#include "present/present.h"

Settings g_settings;
bool g_diorama_frame_active;
static DioramaLayerOrderTable layers;
static ActionTrunkAssets trunk_assets;
static unsigned trunk_asset_requests;
static unsigned castle_asset_requests;
static char castle_token;
const DioramaLayerOrderTable *DioramaLayerManifest_Table(void) { return &layers; }
const DioramaRoomOverride *DioramaLayerManifest_TerrainRoom(const DioramaRoomOverride *room,
                                                            unsigned profile) {
  assert(profile == 0);
  return room;
}
unsigned ActRaiserActionBg_TerrainProfile(void) { return 0; }
const struct ActionVoxelGeometry *ActRaiserActionBg_VoxelGeometry(unsigned group,unsigned room) {
  ++castle_asset_requests;
  return group==2 && room>=2 && room<=8 ? (const struct ActionVoxelGeometry *)&castle_token : NULL;
}
const ActionTrunkAssets *ActRaiserActionBg_TrunkAssets(unsigned group, unsigned room,
                                                       const DioramaRoomOverride *edits) {
  assert(DioramaTrunk_ResolveForMode(g_settings.diorama_mode,group,room,edits).enabled);
  ++trunk_asset_requests;
  return &trunk_assets;
}
uint8 g_ram[kActRaiserWramSize];
static FrameSlot frame;
static ActionSceneEffectFrame scene;
static ActionEffectObserver *seen_observer;
static unsigned expected_ticks, spell_calls, scene_calls, publications;
static unsigned committed_generation;
static unsigned observer_resets;
static unsigned environment_calls, manifest_calls;
static uint16_t expected_scene_clock;
static uint8_t published_group, published_map, published_section;
static bool pending_peek;
static uint8_t scenery_section;
uint8_t ActRaiser_LiveScenerySection(void) { return scenery_section; }
bool ActionObjectSnapshotCapture_Enabled(void) { return false; }

void ActionEffectObserver_Reset(ActionEffectObserver *observer) {
  memset(observer, 0, sizeof(*observer));
  observer->next_generation = 1;
  observer->next_pulse_generation = 1;
  committed_generation = observer->next_generation;
  observer_resets++;
}

void ActionObjectSnapshotCapture_StageAccents(const ActionSceneEffectFrame *snapshot,
    unsigned group, unsigned room, uint16_t clock) {
  assert(snapshot && group == g_ram[kActRaiserWram_MapGroup] &&
         room == g_ram[kActRaiserWram_CurrentMap]);
  assert(clock==expected_scene_clock);
}

void ActionEffects_CaptureFrame(ActionEffectObserver *observer, ActionEffectFrame *dst,
    const uint8_t *wram, size_t size, unsigned ticks) {
  assert(wram == g_ram && size == sizeof(g_ram) && ticks == expected_ticks);
  if (!seen_observer) seen_observer = observer;
  assert(observer == seen_observer);
  /* The same observer survives successive captures and is shared with scene
   * observation, even while lighting and particles are disabled. */
  assert(observer->next_generation == committed_generation);
  ++observer->next_generation;
  ++spell_calls;
  *dst = (ActionEffectFrame){.game_frame = g_ram[kActRaiserWram_GameFrame]};
}
void ActionSceneEffects_CaptureFrame(ActionEffectObserver *observer, ActionSceneEffectFrame *dst,
    const uint8_t *wram, size_t size, unsigned ticks) {
  assert(wram == g_ram && size == sizeof(g_ram) && ticks == expected_ticks);
  assert(observer == seen_observer && observer->next_generation == committed_generation + 1);
  scene_calls++;
  assert(spell_calls == scene_calls);
  observer->scene_map_valid = wram[kActRaiserWram_MapGroup] != kActRaiserMapGroup_NonAction;
  observer->scene_map_group = wram[kActRaiserWram_MapGroup];
  observer->scene_map_number = wram[kActRaiserWram_CurrentMap];
  observer->scene_clock = (uint16_t)(observer->scene_clock + ticks);
  observer->scene_clock_valid=1;
  expected_scene_clock = observer->scene_clock;
  observer->landing_dust.valid = 1;
  *dst = scene;
}
void ActionSceneEffects_CaptureFrameFiltered(ActionEffectObserver *observer,
                                             ActionSceneEffectFrame *dst, const uint8_t *wram,
                                             size_t size, unsigned ticks, bool voxel,
                                             bool native_glow,
                                             const ActionSurfaceField *const *surfaces) {
  (void)voxel;
  (void)surfaces;
  assert(native_glow);
  ActionSceneEffects_CaptureFrame(observer, dst, wram, size, ticks);
}
void ActionEffectManifest_SurfaceFields(unsigned group, unsigned room,
                                        const ActionSurfaceField **fields) {
  (void)group;
  (void)room;
  memset(fields, 0, sizeof(*fields) * kActionSurfaceFieldKinds);
}
bool ActionEffectManifest_ReplacesGlowField(unsigned group, unsigned room) {
  (void)group;
  (void)room;
  return false;
}
void ActionEnvironmentalEffects_CaptureFrame(ActionEffectObserver *observer,
    ActionSceneEffectFrame *dst, const uint8_t *wram, size_t size) {
  assert(observer == seen_observer && dst != &frame.action_scene_effects);
  assert(wram == g_ram && size == sizeof(g_ram));
  assert(g_settings.action_environmental_effects);
  environment_calls++;
}
void ActionEnvironmentalEffects_CaptureFrameFiltered(
    ActionEffectObserver *observer, ActionSceneEffectFrame *dst, const uint8_t *wram, size_t size,
    bool native_ray_field, bool native_water_field, bool native_atmosphere_field,
    bool native_moon_field, bool native_marsh_field, bool native_castle_field) {
  assert(native_ray_field && native_water_field && native_atmosphere_field && native_moon_field &&
         native_marsh_field && native_castle_field);
  ActionEnvironmentalEffects_CaptureFrame(observer,dst,wram,size);
}
bool ActionEffectManifest_ReplacesCastleField(unsigned group, unsigned room) {
  (void)group;
  (void)room;
  return false;
}
bool ActionEffectManifest_ReplacesMarshField(unsigned group, unsigned room) {
  (void)group;
  (void)room;
  return false;
}
bool ActionEffectManifest_ReplacesMoonField(unsigned group, unsigned room) {
  (void)group;
  (void)room;
  return false;
}
bool ActionEffectManifest_ReplacesWaterField(unsigned group, unsigned room) {
  (void)group;
  (void)room;
  return false;
}
bool ActionEffectManifest_ReplacesAtmosphereField(unsigned group, unsigned room) {
  (void)group;
  (void)room;
  return false;
}
bool ActionEffectManifest_ReplacesRayField(unsigned group,unsigned room) {
  (void)group;
  (void)room;
  return false;
}
void Diorama_PublishLiveLayerSection(uint8_t group, uint8_t map, uint8_t section) {
  assert(scene_calls == spell_calls);
  assert(frame.diorama_map_group == group && frame.diorama_map_number == map);
  assert(frame.diorama_layer_section == section);
  published_group = group;
  published_map = map;
  published_section = section;
  publications++;
}

void ActionEffectManifest_Apply(unsigned group, unsigned room, uint16_t clock,
    const uint8_t *ram, size_t size, bool voxel, ActionSceneEffectFrame *value) {
  assert(ram == g_ram && size == kActRaiserWramSize);
  assert(voxel == (g_diorama_frame_active && g_settings.diorama_mode == kAction3D_Voxel));
  assert(clock == expected_scene_clock);
  manifest_calls++;
  assert(group == g_ram[kActRaiserWram_MapGroup] && room == g_ram[kActRaiserWram_CurrentMap]);
  assert(value != &frame.action_scene_effects);
}

static void Capture(unsigned ticks, uint8_t section) {
  expected_ticks = ticks;
  const unsigned previous_calls = spell_calls;
  const unsigned previous_environment_calls = environment_calls;
  const unsigned previous_manifest_calls = manifest_calls;
  const unsigned builds = pending_peek ? 0 : 1;
  const unsigned previous_publications = publications;
  ActionEffectCapture_CaptureFrame(&frame);
  committed_generation = seen_observer->next_generation;
  pending_peek = false;
  assert(spell_calls == previous_calls + builds && publications == previous_publications + 1);
  assert(frame.action_effects.game_frame == g_ram[kActRaiserWram_GameFrame]);
  assert(frame.action_scene_effects.decoration_count ==
      (g_settings.action_environmental_effects ? scene.decoration_count : 0));
  assert(frame.action_scene_effects.decoration_visible_count ==
      (g_settings.action_environmental_effects ? scene.decoration_visible_count : 0));
  assert(frame.action_scene_effects.effect_count == scene.effect_count);
  assert(frame.action_effect_lighting == g_settings.action_effect_lighting);
  assert(frame.action_effect_particles == g_settings.action_effect_particles);
  assert(frame.action_environmental_effects == g_settings.action_environmental_effects);
  assert(frame.action_scene_clock == expected_scene_clock);
  assert(environment_calls == previous_environment_calls +
      (g_settings.action_environmental_effects ? builds : 0));
  assert(manifest_calls == previous_manifest_calls +
      (g_settings.action_environmental_effects && seen_observer->scene_map_valid ? builds : 0));
  assert(published_group == g_ram[kActRaiserWram_MapGroup]);
  assert(published_map == g_ram[kActRaiserWram_CurrentMap]);
  assert(published_section == section);
  assert(frame.timestamp_ns == 123 && frame.snes_width == 320 && frame.sim.master_enabled);
}

int main(void) {
  frame.timestamp_ns = 123;
  frame.snes_width = 320;
  frame.sim.master_enabled = true;
  g_ram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_Aitos;
  g_ram[kActRaiserWram_CurrentMap] = 2;
  g_settings.action_effect_lighting = true;
  g_settings.action_effect_particles = false;
  g_settings.action_environmental_effects = true;
  for (int i = 0; i < 5; i++) ActionEffectGameplayClock_CompletePass();
  Capture(0, kDioramaLayerSection_Room); /* First capture seeds the clock. */
  /* Native pause advances emulated vblanks without completing gameplay/OAM.
   * Both it and repeated host-paused captures must supply a zero delta. */
  g_ram[kActRaiserWram_GameFrame] = 99;
  Capture(0, kDioramaLayerSection_Room);
  Capture(0, kDioramaLayerSection_Room);
  for (int i = 0; i < 3; i++) ActionEffectGameplayClock_CompletePass();
  scene.decoration_count = 2;
  scene.decorations[0].kind = kActionEffect_WallTorch;
  scene.decorations[1].kind = kActionEffect_AitosWaterfall;
  /* Repeated read-only receiver preparation must neither consume pending
   * ticks nor perturb native identity, dust or velocity observation. */
  const unsigned before_peek = spell_calls;
  ActionSceneEffectFrame peek, repeat;
  expected_ticks = 3;
  ActionEffectCapture_BeginFrame();
  assert(ActionEffectCapture_VisualClock()==3);
  ActionEffectCapture_PeekScene(&peek);
  ActionEffectCapture_PeekScene(&repeat);
  assert(!memcmp(&peek,&repeat,sizeof(peek)));
  assert(spell_calls == before_peek + 1); /* one build shared by both reads */
  assert(ActionEffectCapture_VisualClock()==3); /* pending ticks not consumed */
  pending_peek = true;
  g_ram[kActRaiserWram_CurrentMap]=3;
  assert(ActionEffectCapture_VisualClock()==99); /* Handoff reseeds from ROM time. */
  g_ram[kActRaiserWram_CurrentMap]=2;
  Capture(3, kDioramaLayerSection_AitosWaterfall);
  /* A discarded transaction cannot commit observer history or consume ticks.
   * The next transaction must see edited/restored state even at the same ROM
   * game-frame counter. Only the subsequently published snapshot commits it. */
  ActionEffectGameplayClock_CompletePass();
  expected_ticks = 1;
  ActionEffectCapture_BeginFrame();
  ActionEffectCapture_PeekScene(&peek);
  assert(ActionEffectCapture_VisualClock() == 4);
  scene.decorations[0].world_x = 300;
  ActionEffectCapture_BeginFrame();
  ActionEffectCapture_PeekScene(&repeat);
  assert(repeat.decorations[0].world_x == 300 && peek.decorations[0].world_x != 300);
  assert(ActionEffectCapture_VisualClock() == 4);
  pending_peek = true;
  Capture(1, kDioramaLayerSection_AitosWaterfall);
  assert(ActionEffectCapture_VisualClock() == 4);
  /* Off removes only ambient accents, keeps actor effects and still selects
   * the waterfall's authored layout. Re-enabling restores the current list. */
  scene.effect_count = scene.visible_count = 1;
  scene.decoration_visible_count = 2;
  seen_observer->landing_dust.valid = 1;
  seen_observer->landing_dust.puffs[0].active = 1;
  g_settings.action_environmental_effects = false;
  Capture(0, kDioramaLayerSection_AitosWaterfall);
  assert(!seen_observer->landing_dust.valid && !seen_observer->landing_dust.puffs[0].active);
  g_settings.action_environmental_effects = true;
  Capture(0, kDioramaLayerSection_AitosWaterfall);
  scene.decoration_overflow = true;
  Capture(0, kDioramaLayerSection_Room); /* Partial capture cannot select an override. */
  scene.decoration_overflow = false;
  scene.decoration_count = 1;
  Capture(0, kDioramaLayerSection_Room);
  scene.decoration_count = 0;
  g_ram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_NonAction;
  g_ram[kActRaiserWram_CurrentMap] = kActRaiserNonActionMap_Fillmore;
  Capture(0, kDioramaLayerSection_Room); /* Do not retain a prior room's section. */
  g_settings.action_effect_lighting = false;
  g_settings.action_effect_particles = true;
  for (int i = 0; i < kFrameTimingMaximumElapsedTicks + 10; i++)
    ActionEffectGameplayClock_CompletePass();
  Capture(kFrameTimingMaximumElapsedTicks, kDioramaLayerSection_Room);
  g_settings.action_effect_particles = false;
  ActionEffectGameplayClock_CompletePass();
  Capture(1, kDioramaLayerSection_Room);
  g_ram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_DeathHeim;
  g_ram[kActRaiserWram_CurrentMap] = kActRaiserDeathHeimMap_Hub;
  scenery_section = kDioramaLayerSection_DeathHeimCompletion;
  scene.decoration_count = 1;
  scene.decorations[0].kind = kActionEffect_AitosWaterfall;
  Capture(0, kDioramaLayerSection_DeathHeimCompletion);
  scene.decoration_count = 0;
  scenery_section = kDioramaLayerSection_Room;
  Capture(0, kDioramaLayerSection_Room);
  /* Mode changes publish immutable enclosure ownership even with ambience
   * disabled. Ordinary Diorama must not request assets or retain a trunk. */
  g_ram[kActRaiserWram_MapGroup] = 6;
  g_ram[kActRaiserWram_CurrentMap] = 6;
  g_diorama_frame_active = true;
  g_settings.action_environmental_effects = false;
  const int modes[]={kAction3D_Voxel,kAction3D_Diorama,kAction3D_Off,kAction3D_Voxel};
  for(unsigned i=0;i<sizeof(modes)/sizeof(*modes);++i){
    const unsigned before=trunk_asset_requests;
    g_settings.diorama_mode = modes[i];
    Capture(0, kDioramaLayerSection_Room);
    const bool voxel=modes[i]==kAction3D_Voxel;
    assert(frame.diorama_trunk_settings.enabled==voxel);
    assert(frame.diorama_trunk==(voxel?&trunk_assets:NULL));
    assert(trunk_asset_requests==before+(unsigned)voxel);
  }
  g_ram[kActRaiserWram_MapGroup] = 2;
  g_ram[kActRaiserWram_CurrentMap] = 8;
  for(unsigned i=0;i<sizeof(modes)/sizeof(*modes);++i) {
    const unsigned before=castle_asset_requests;
    g_settings.diorama_mode = modes[i];
    Capture(0, kDioramaLayerSection_Room);
    const bool voxel=modes[i]==kAction3D_Voxel;
    assert(frame.diorama_voxel==(voxel ? (const struct ActionVoxelGeometry *)&castle_token : NULL));
    assert(castle_asset_requests==before+(unsigned)voxel);
    assert(!frame.diorama_trunk);
  }

  g_diorama_frame_active = false;
  g_settings.diorama_mode = kAction3D_Off;
  const unsigned live_calls = spell_calls;
  const unsigned previous_resets = observer_resets;
  frame.action_effects.effect_count = 1;
  frame.action_scene_effects.effect_count = 1;
  ActionEffectGameplayClock_CompletePass();
  ActionEffectCapture_CaptureFrame(&frame);
  assert(spell_calls == live_calls && observer_resets == previous_resets);
  assert(!frame.action_effects.effect_count && !frame.action_scene_effects.effect_count);
  g_settings.action_effect_particles = true;
  Capture(0, kDioramaLayerSection_Room);
  assert(observer_resets == previous_resets + 1);

  puts("Action capture: shared gameplay clock, pause, settings, 3D mode ownership and section "
       "publication passed");
  return 0;
}
