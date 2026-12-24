#include "action/action_effect_capture.h"
#include "app/runtime_log.h"
#include "action/action_effect_manifest.h"
#include "action/action_trunk_life.h"
#include "action/action_woodland.h"
#include "actraiser/actraiser_action_bg.h"

#include <stdio.h>
#include <string.h>

#include "action/action_effect_clock.h"
#include "dev/action_object_snapshot_capture.h"
#include "action/action_effects.h"
#include "actraiser_game.h"
#include "actraiser/actraiser_rtl.h"
#include "app/settings.h"
#include "diorama/diorama.h"
#include "diorama/diorama_layer_order.h"
#include "diorama/diorama_layer_manifest.h"
#include "present/present.h"

/* Capture history follows this running game, independently of GPU resources.
 * Only completed gameplay/OAM passes advance it; native pause and host-paused
 * redraws do not age effects. Both spell and scene capture share one delta. */
static ActionEffectObserver s_action_effect_observer;
static ActionEffectTickClock s_action_effect_tick_clock;
static bool s_capture_active;

static const DioramaRoomOverride *CurrentTrunkRoom(void) {
  if (!DioramaTrunk_Room(g_ram[kActRaiserWram_MapGroup], g_ram[kActRaiserWram_CurrentMap]))
    return NULL;
  return DioramaLayerManifest_TerrainRoom(DioramaLayerOrder_Find(
      DioramaLayerManifest_Table(), g_ram[kActRaiserWram_MapGroup],
      g_ram[kActRaiserWram_CurrentMap]), ActRaiserActionBg_TerrainProfile());
}

uint16_t ActionEffectCapture_VisualClock(void) {
  const uint16_t game_clock =
      (uint16_t)(g_ram[kActRaiserWram_GameFrame] | g_ram[kActRaiserWram_GameFrame + 1] << 8);
  if(!s_capture_active || !s_action_effect_observer.scene_clock_valid ||
      !s_action_effect_observer.scene_map_valid ||
      s_action_effect_observer.scene_map_group!=g_ram[kActRaiserWram_MapGroup] ||
      s_action_effect_observer.scene_map_number!=g_ram[kActRaiserWram_CurrentMap])return game_clock;
  ActionEffectTickClock pending=s_action_effect_tick_clock;
  return (uint16_t)(s_action_effect_observer.scene_clock+ActionEffectTickClock_Capture(&pending));
}

/* A PPU transaction and its following snapshot observe the same completed
 * gameplay pass. Receiver classification borrows this pending capture; only
 * publication commits its clock and history. Explicit invalidation at the
 * next transaction also covers save loads and native paused frames. */
static struct {
  bool valid;
  ActionEffectObserver observer;
  ActionEffectTickClock clock;
  ActionEffectFrame spells;
  ActionSceneEffectFrame scene;
  uint8_t section;
} s_pending;

void ActionEffectCapture_BeginFrame(void) { s_pending.valid = false; }

static void PreparePendingFrame(void);

void ActionEffectCapture_PeekScene(ActionSceneEffectFrame *frame) {
  if (!frame) return;
  PreparePendingFrame();
  *frame = s_pending.scene;
}

static void ReportCapturedActionEffects(const FrameSlot *dst) {
  /* Capture-side twin of present_action_effects.c's "[action-fx] first spell geometry
   * submitted". Together the two lines localise any future silence: neither
   * means no spell was ever identified in WRAM, capture-only means the
   * identification works but the renderer never drew it. Chasing that
   * distinction by hand is what exposed an incorrectly wide animation-bank
   * read. */
  if (dst->action_effects.effect_count) {
    static bool announced;
    if (!announced) {
      announced = true;
      RuntimeLog_Printf("[action-fx] first spell captured: kind=%u part(s)=%u "
              "visible=%u (lighting=%d particles=%d)\n",
              dst->action_effects.controller_kind,
              dst->action_effects.effect_count,
              dst->action_effects.visible_count,
              g_settings.action_effect_lighting,
              g_settings.action_effect_particles);
    }
  }
  if (dst->action_scene_effects.effect_count ||
      dst->action_scene_effects.decoration_count) {
    static bool announced_scene;
    if (!announced_scene) {
      announced_scene = true;
      RuntimeLog_Printf("[action-fx] first scene accents captured: actors=%u/%u "
              "decorations=%u/%u (lighting=%d particles=%d)\n",
              dst->action_scene_effects.effect_count,
              dst->action_scene_effects.visible_count,
              dst->action_scene_effects.decoration_count,
              dst->action_scene_effects.decoration_visible_count,
              g_settings.action_effect_lighting,
              g_settings.action_effect_particles);
    }
  }
  /* Spawn probe for the reported "Stardust starts at ground level" bug. The
   * catalogue says a star's launch position is chosen at the VIEWPORT TOP/
   * RIGHT EDGE and it then descends; if it instead appears at the ground it
   * exits the bottom of the screen almost immediately. Mid-flight snapshots
   * cannot distinguish those, so this reports the FIRST frame of each actor
   * (age_ticks 0) with the camera and the screen-relative Y that the launch
   * arithmetic is supposed to have produced. Bounded so a 16-launch cast
   * cannot flood the log. */
  if (dst->action_effects.effect_count) {
    static unsigned spawn_reports;
    int16_t camera_x = (int16_t)ActRaiser_ReadWram16(kActRaiserWram_Bg1CameraX);
    int16_t camera_y = (int16_t)ActRaiser_ReadWram16(kActRaiserWram_Bg1CameraY);
    int ground = (int)(ActRaiser_ReadWram16(kActRaiserWram_PlayerPositionY) -
                       camera_y + 16);
    for (uint8_t i = 0;
         i < dst->action_effects.effect_count && spawn_reports < 24u; i++) {
      const ActionEffectInstance *e = &dst->action_effects.effects[i];
      /* Two distinct moments, and confusing them is what made the first pass
       * at this misleading:
       *   CREATE — the actor appears on the player, still (velocity 0).
       *   LAUNCH — the handler has relocated it and given it a velocity. THIS
       *            is the position the catalogue says should be the viewport
       *            top/right edge, and the one to compare against the ground.
       * phase_ticks resets on every phase change, so ==0 is the entry frame. */
      const char *moment = NULL;
      if (e->phase == kActionEffectPhase_StardustPreLaunch && !e->age_ticks)
        moment = "CREATE";
      else if (e->phase == kActionEffectPhase_StardustLaunch &&
               !e->phase_ticks)
        moment = "LAUNCH";
      if (!moment) continue;
      spawn_reports++;
      RuntimeLog_Printf("[action-fx spawn] %s slot=$%04X world=(%d,%d) cam=(%d,%d) "
              "screen=(%d,%d) vel=(%d,%d) age=%u "
              "[viewport top screen_y=0, ground screen_y~%d]\n",
              moment, e->record_address, e->world_x, e->world_y,
              camera_x, camera_y, e->world_x - camera_x, e->world_y - camera_y,
              e->velocity_x, e->velocity_y, e->age_ticks, ground);
    }
  }

  /* Census: print the exact identity of active cohort slots the spell table
   * did not recognise. These slots remain unrendered; the report supplies
   * evidence for correcting the rules in action_effects.c. Rate-limit to one
   * report per controller kind so a long cast cannot flood the log. */
  if (dst->action_effects.unmatched_count) {
    static uint16_t reported_kinds;
    uint16_t bit = (uint16_t)(1u << (dst->action_effects.controller_kind & 15));
    if (!(reported_kinds & bit)) {
      reported_kinds |= bit;
      for (uint8_t i = 0; i < dst->action_effects.unmatched_count; i++) {
        const ActionEffectUnmatched *u = &dst->action_effects.unmatched[i];
        RuntimeLog_Printf("[action-fx census] spell=%u slot=$%04X unmatched: "
                "anim=$%02X:%04X state=%u visual=%u comp=$%04X "
                "flip=$%04X status=$%04X\n",
                dst->action_effects.controller_kind, u->record_address,
                u->animation_bank, u->animation_address, u->animation_state,
                u->visual, u->composition, u->flip_attributes, u->status);
      }
    }
  }
}

static void PreparePendingFrame(void) {
  if (s_pending.valid) return;
  if (!s_capture_active) {
    ActionEffectObserver_Reset(&s_action_effect_observer);
    ActionEffectTickClock_Reset(&s_action_effect_tick_clock);
  }
  s_pending.observer = s_action_effect_observer;
  s_pending.clock = s_action_effect_tick_clock;
  /* $00:8C98 publishes only completed gameplay/OAM passes and is skipped by
   * native pause/freeze. Capture through the shared adapter so production and
   * its regression consume the identical publisher/read/delta chain. */
  const unsigned action_effect_ticks =
      ActionEffectTickClock_Capture(&s_pending.clock);
  ActionEffects_CaptureFrame(&s_pending.observer, &s_pending.spells,
                             g_ram,
                             kActRaiserWramSize, action_effect_ticks);
  const ActionSurfaceField *surfaces[kActionSurfaceFieldKinds];
  ActionEffectManifest_SurfaceFields(g_ram[kActRaiserWram_MapGroup],
                                     g_ram[kActRaiserWram_CurrentMap], surfaces);
  const bool voxel = g_diorama_frame_active && g_settings.diorama_mode == kAction3D_Voxel;
  ActionSceneEffects_CaptureFrameFiltered(
      &s_pending.observer, &s_pending.scene, g_ram, kActRaiserWramSize, action_effect_ticks, voxel,
      !ActionEffectManifest_ReplacesGlowField(g_ram[kActRaiserWram_MapGroup],
                                              g_ram[kActRaiserWram_CurrentMap]),
      surfaces);
  if (g_settings.action_environmental_effects)
    ActionEnvironmentalEffects_CaptureFrameFiltered(
        &s_pending.observer, &s_pending.scene, g_ram, kActRaiserWramSize,
        !ActionEffectManifest_ReplacesRayField(g_ram[kActRaiserWram_MapGroup],
                                               g_ram[kActRaiserWram_CurrentMap]),
        !ActionEffectManifest_ReplacesWaterField(g_ram[kActRaiserWram_MapGroup],
                                                 g_ram[kActRaiserWram_CurrentMap]),
        !ActionEffectManifest_ReplacesAtmosphereField(g_ram[kActRaiserWram_MapGroup],
                                                      g_ram[kActRaiserWram_CurrentMap]),
        !ActionEffectManifest_ReplacesMoonField(g_ram[kActRaiserWram_MapGroup],
                                                g_ram[kActRaiserWram_CurrentMap]),
        !ActionEffectManifest_ReplacesMarshField(g_ram[kActRaiserWram_MapGroup],
                                                 g_ram[kActRaiserWram_CurrentMap]),
        !ActionEffectManifest_ReplacesCastleField(g_ram[kActRaiserWram_MapGroup],
                                                  g_ram[kActRaiserWram_CurrentMap]));
  else
    memset(&s_pending.observer.landing_dust, 0,
        sizeof(s_pending.observer.landing_dust));
  s_pending.section = ActRaiser_LiveScenerySection();
  if (s_pending.section == kDioramaLayerSection_Room && !s_pending.scene.decoration_overflow)
    for (unsigned i = 0; i < s_pending.scene.decoration_count; ++i)
      if (s_pending.scene.decorations[i].kind == kActionEffect_AitosWaterfall) {
        s_pending.section = kDioramaLayerSection_AitosWaterfall;
        break;
      }
  if (!g_settings.action_environmental_effects) {
    s_pending.scene.decoration_count = 0;
    s_pending.scene.decoration_visible_count = 0;
  }
  ActionObjectSnapshotCapture_StageAccents(&s_pending.scene,
      g_ram[kActRaiserWram_MapGroup], g_ram[kActRaiserWram_CurrentMap],
      s_pending.observer.scene_clock);
  if (g_settings.action_environmental_effects && s_pending.observer.scene_map_valid) {
    ActionEffectManifest_Apply(g_ram[kActRaiserWram_MapGroup], g_ram[kActRaiserWram_CurrentMap],
        s_pending.observer.scene_clock, g_ram, kActRaiserWramSize, voxel, &s_pending.scene);
  }
  if (!g_settings.action_effect_lighting)
    for (unsigned i = 0; i < s_pending.scene.effect_count; ++i)
      s_pending.scene.effects[i].flags |= kActionEffectFlag_LightingOff;
  const unsigned group=g_ram[kActRaiserWram_MapGroup],room=g_ram[kActRaiserWram_CurrentMap];
  ActionWoodland_Capture(&s_pending.observer.woodland,&s_pending.scene,group,room,
      ActRaiserActionBg_TerrainProfile(),s_pending.observer.scene_clock,
      g_settings.action_environmental_effects&&g_settings.action_effect_particles);
  const DioramaRoomOverride *trunk_room=CurrentTrunkRoom();
  DioramaTrunkSettings trunk =
      DioramaTrunk_ResolveForMode(g_settings.diorama_mode, group, room, trunk_room);
  trunk.enabled &= g_diorama_frame_active&&g_settings.action_environmental_effects;
  ActionTrunk_Capture(&s_pending.observer.trunk,&s_pending.scene,
      trunk.enabled?ActRaiserActionBg_TrunkAssets(group,room,trunk_room):NULL,
      trunk,s_pending.observer.scene_clock,g_settings.action_effect_particles);
  s_pending.valid = true;
}

void ActionEffectCapture_CaptureFrame(FrameSlot *dst) {
  dst->diorama_map_group = g_ram[kActRaiserWram_MapGroup];
  dst->diorama_map_number = g_ram[kActRaiserWram_CurrentMap];
  dst->action_effect_lighting = g_settings.action_effect_lighting;
  dst->action_effect_particles = g_settings.action_effect_particles;
  dst->action_environmental_effects = g_settings.action_environmental_effects;
  if (!s_pending.valid && !g_diorama_frame_active &&
      !dst->action_effect_lighting && !dst->action_effect_particles &&
      !dst->action_environmental_effects && !g_settings.scene_inspector &&
      !ActionObjectSnapshotCapture_Enabled()) {
    /* Flat presentation has no FX consumers in this configuration. Start new
     * histories from the live scene when the player turns effects back on. */
    s_capture_active = false;
    dst->action_effects = (ActionEffectFrame){0};
    dst->action_scene_effects = (ActionSceneEffectFrame){0};
    dst->diorama_layer_section = ActRaiser_LiveScenerySection();
    Diorama_PublishLiveLayerSection(dst->diorama_map_group,
        dst->diorama_map_number, dst->diorama_layer_section);
    return;
  }

  PreparePendingFrame();
  s_capture_active = true;
  s_action_effect_observer = s_pending.observer;
  s_action_effect_tick_clock = s_pending.clock;
  dst->action_effects = s_pending.spells;
  dst->action_scene_effects = s_pending.scene;
  dst->action_scene_clock = s_pending.observer.scene_clock;
  dst->diorama_layer_section = s_pending.section;
  s_pending.valid = false;
  dst->diorama_voxel = g_diorama_frame_active && g_settings.diorama_mode == kAction3D_Voxel
      ? ActRaiserActionBg_VoxelGeometry(dst->diorama_map_group, dst->diorama_map_number) : NULL;
  const DioramaRoomOverride *trunk_room=CurrentTrunkRoom();
  dst->diorama_trunk_settings = DioramaTrunk_ResolveForMode(
      g_settings.diorama_mode, dst->diorama_map_group, dst->diorama_map_number, trunk_room);
  dst->diorama_trunk=g_diorama_frame_active&&dst->diorama_trunk_settings.enabled?
      ActRaiserActionBg_TrunkAssets(dst->diorama_map_group,dst->diorama_map_number,trunk_room):NULL;
  Diorama_PublishLiveLayerSection(
      dst->diorama_map_group, dst->diorama_map_number,
      dst->diorama_layer_section);
  ReportCapturedActionEffects(dst);
}
