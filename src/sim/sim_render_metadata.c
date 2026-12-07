#include "sim/sim_render_metadata.h"
#include "app/runtime_log.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>   /* getenv: AR_SIM_ERUPTION_HLE */
#include <string.h>

#include "actraiser_game.h"
#include "actraiser_world_locations.h"
#include "constants.h"
#include "sim/sim_world_map.h"

_Static_assert(kSimMaxSourceRecords ==
                   kActRaiserSimFixedRecordCount +
                       kActRaiserSimWorldRecordCount,
               "effect/source tracker capacity must cover both SIM tiers");
_Static_assert(kSimMaxResolvedParts <= UINT8_MAX,
               "SimRenderObject part counters must hold the part capacity");

typedef struct SimMetadataProducer {
  bool active;
  bool record_active;
  bool world_started;
  uint32_t build_serial;
  uint32_t integrity_flags;
  uint16_t last_record_address;
  uint16_t last_oam_cursor;
  uint16_t emitted_oam_count;
  uint16_t claimed_oam_count;
  uint16_t part_count;
  uint16_t synthetic_part_count;
  uint16_t synthetic_part_overflow_count;
  uint16_t world_emitted_count;
  uint8_t world_oam_first;
  bool atlas_valid;
  uint16_t atlas_width, atlas_height;
  uint16_t atlas_used_width, atlas_used_height;
  uint8_t source_count;
  uint8_t zero_oam_source_count;
  uint16_t object_count;
  uint8_t current_source;
  uint8_t claimed_oam[128];
  SimSourceRecord sources[kSimMaxSourceRecords];
  SimRenderObject objects[kSimMaxRenderObjects];
  SrPpuObjPart parts[kSimMaxResolvedParts];
} SimMetadataProducer;

static SimMetadataProducer s_sim_metadata;

typedef struct SimEffectLifetime {
  bool active;
  bool visible;
  uint8_t kind;
  uint8_t phase;
  uint8_t color_family;
  uint32_t generation;
  uint32_t pulse_generation;
  uint32_t last_build_serial;
  uint16_t age_ticks;
  uint16_t phase_ticks;
  uint16_t pulse_ticks;
  uint16_t ticks_since_visible;
  /* Authentic path history for kinds whose art travels, newest at index 0.
   * This is the only place the metadata layer remembers where something used
   * to be, and it lives beside the generation that validates it: a broken
   * continuity clears the whole path in the same branch that starts the new
   * generation, so a reused record slot can never publish a stranger's
   * trajectory. */
  uint8_t trail_count;
  uint8_t trail_skip;
  SimEffectTrailPoint trail[kSimEffectTrailSamples];
} SimEffectLifetime;

/* Push this tick's position onto the path.
 *
 * The head is rewritten every build so the flame end stays exactly on the
 * thing it is trailing, but the array only SHIFTS every kSimEffectTrailStride
 * builds -- so a bounded path covers a long flight. Index n is therefore
 * about n * stride ticks old, and index 0 is now. Called at most once per
 * producer build. */
static void PushEffectTrailSample(SimEffectLifetime *lifetime,
                                  uint16_t world_x, uint16_t world_y,
                                  int16_t height) {
  const SimEffectTrailPoint head = { world_x, world_y, height };
  if (!lifetime->trail_count) {
    lifetime->trail[0] = head;
    lifetime->trail_count = 1;
    lifetime->trail_skip = 0;
    return;
  }
  if (++lifetime->trail_skip >= kSimEffectTrailStride) {
    lifetime->trail_skip = 0;
    for (int i = kSimEffectTrailSamples - 1; i > 0; i--)
      lifetime->trail[i] = lifetime->trail[i - 1];
    if (lifetime->trail_count < kSimEffectTrailSamples)
      lifetime->trail_count++;
  }
  lifetime->trail[0] = head;
}

/* Producer builds this kind runs before it starts leaving a path behind it.
 * Keyed on the kind rather than applied to all of them, because the reason is
 * the eruption's: a fountain of fireballs all launched from one point buries
 * that point in its own smoke. */
static uint16_t EffectTrailStartDelay(SimEffectKind kind,
                                      uint32_t generation) {
  if (kind != kSimEffect_VolcanoFireball) return 0;
  /* Jittered per THROW and never per frame: a delay that moved under a
   * flight in progress would make the tail crawl forward through its own
   * smoke. The generation is exactly one throw's identity, and hashing it
   * keeps this a pure function of state the ROM cannot observe -- no shared
   * RNG is touched, so the presentation still cannot perturb the game. */
  uint32_t noise = generation * 2654435761u;
  noise ^= noise >> 15;
  return (uint16_t)(kSimEffectTrailLaunchDelay +
                    noise % (uint32_t)kSimEffectTrailLaunchJitter);
}

/* Only the kinds that actually move retain a path. A stationary emitter would
 * otherwise publish eight copies of one point for a renderer to smear. */
static bool EffectKindTravels(SimEffectKind kind) {
  switch (kind) {
    case kSimEffect_VolcanoFireball:
      return true;
    case kSimEffect_None:
    case kSimEffect_LightningMiracle:
    case kSimEffect_BlueDragonLightning:
    case kSimEffect_TownCreationLightning:
    case kSimEffect_RedDemonFire:
    case kSimEffect_GroundFire:
    case kSimEffect_HouseFire:
    case kSimEffect_VolcanoGroundFire:
      break;
  }
  return false;
}

/* Fixed and world records are separate address spaces with overlapping local
 * indices. Keep both tiers in the same bounded tracker without letting fixed
 * slot N alias world slot N; current semantic emitters happen to be world
 * records, but fixed-tier effects remain representable without aliasing. */
static SimEffectLifetime s_effect_lifetimes[kSimMaxSourceRecords];
static bool s_effect_lifetimes_used;
static uint32_t s_next_effect_generation;
static int RecordIndex(uint16_t record_address, bool world_record);
static int EffectLifetimeIndex(const SimSourceRecord *source);

static uint16_t SaturatingTick(uint16_t value) {
  return value == UINT16_MAX ? value : (uint16_t)(value + 1);
}

static uint32_t NextEffectGeneration(void) {
  if (++s_next_effect_generation == 0) ++s_next_effect_generation;
  return s_next_effect_generation;
}

static void ClearEffectLifetimes(void) {
  if (!s_effect_lifetimes_used) return;
  memset(s_effect_lifetimes, 0, sizeof(s_effect_lifetimes));
  s_effect_lifetimes_used = false;
}

static void ResetProjectileArcs(void);

static void ResetEffectLifetimes(void) {
  ClearEffectLifetimes();
  ResetProjectileArcs();
  s_next_effect_generation = 0;
}

/* D3c classification tables.  Every entry is transcribed from the locked
 * height policy in docs/actraiser-1/sim-object-catalog.md; the renderer must never
 * rediscover a height from OAM attributes or pixel shape. */
enum {
  /* Record classes with a real 16-entry state table; all are flying. */
  kSimRecordClass_Angel = 0x0C,
  kSimRecordClass_EnemyFirst = 0x12,
  kSimRecordClass_BlueDragon = 0x12,
  kSimRecordClass_RedDemon = 0x14,
  kSimRecordClass_EnemyLast = 0x15,
  /* $01:B9EC state 6 is the Blue Dragon's building strike. The canonical
   * replay holds it for exactly the 33 frames that bracket every
   * $E1BD/$E209/$E255 bolt, and the ROM drops the record onto the target
   * itself, so the body must share the bolt's plane for those frames. */
  kSimRecordState_BlueDragonStrike = 6,
  kSimRecordState_RedDemonAttackFirst = 7,
  kSimRecordState_RedDemonAttackLast = 9,
  kSimComposition_BlueDragonBoltA = 0xE1BD,
  kSimComposition_BlueDragonBoltB = 0xE209,
  kSimComposition_BlueDragonBoltC = 0xE255,
  /* The miracle cloud family's own ground shadow ellipse. Inside the
   * $D9E5-$DCD2 range but not part of what hangs in the sky. */
  kSimComposition_MiracleCloudShadow = 0xDA22,
};

static bool CompositionIn(uint16_t composition, uint16_t first,
                          uint16_t last) {
  return composition >= first && composition <= last;
}

/* Position/direction cursors painted onto the selected map square. $D233-$D302
 * are the ROM's cursor family; $D993 is the separate 64x64 hollow square (a
 * 4x4 grid of 16px parts with the centre four omitted, palette 6) used as the
 * path/area selector during Direct the People and targeted miracles. It sits
 * outside the cursor range and is easy to mistake for the neighbouring miracle
 * cloud effects, which start at $D9E5 and use palette 2. */
static bool IsMapPlaneCursorComposition(uint16_t composition) {
  return (composition >= 0xD233 && composition <= 0xD302) ||
      composition == 0xD993;
}

/* The four 64x64 eight-part selector squares sharing the bubble range. They
 * are the same shape as the $D233-$D302 cursor family and lie ON the map, so
 * they must not be lifted onto a roof or promoted above the town. Listed by
 * address because the classifier sees only a composition number -- the shape
 * that distinguishes them lives in the ROM table, not in this input. */
static bool IsMapSelectorSquareComposition(uint16_t composition) {
  return composition == 0xD4E5 || composition == 0xD4FA ||
      composition == 0xD538 || composition == 0xD576;
}

static bool IsTownStatusBubbleComposition(uint16_t composition) {
  return composition >= 0xD32B && composition <= 0xD686 &&
      !IsMapSelectorSquareComposition(composition);
}

static bool IsAngelArrowComposition(uint16_t composition) {
  return composition == 0xD967 || composition == 0xD972 ||
      composition == 0xD97D || composition == 0xD988;
}

static bool IsBuildingZapComposition(uint16_t composition) {
  return composition == kSimComposition_BlueDragonBoltA ||
      composition == kSimComposition_BlueDragonBoltB ||
      composition == kSimComposition_BlueDragonBoltC;
}

typedef struct TownCreationLightningPhaseDesc {
  uint16_t composition;
  int16_t strike_y;
  uint8_t phase;
} TownCreationLightningPhaseDesc;

/* Spawn selector $0504 initializes script $01:A8BB. Live run 20260803-133014
 * shows the resulting actors as world-tier process $000E records whose raw
 * +$06 retains $A8BB. Each visible bolt is held for two ticks and followed by
 * two ticks of the deliberately offscreen $E527 sentinel. All four terminate
 * at local (8,80): the first pair end in one 8x8 tile at (4,76), while the
 * last pair end in a 16x16 impact block at (0,72). Their shared centre also
 * keeps particle tails stationary in gaps. */
static const TownCreationLightningPhaseDesc kTownCreationLightningPhases[] = {
  { 0xE9CC, 80, kSimEffectPhase_TownCreationBoltA },
  { 0xE527, 80, kSimEffectPhase_TownCreationGap },
  { 0xEA27, 80, kSimEffectPhase_TownCreationBoltB },
  { 0xEA82, 80, kSimEffectPhase_TownCreationBoltC },
  { 0xEAEC, 80, kSimEffectPhase_TownCreationBoltD },
};

static const TownCreationLightningPhaseDesc *FindTownCreationLightningPhase(
    uint16_t composition) {
  for (size_t i = 0;
       i < sizeof(kTownCreationLightningPhases) /
           sizeof(kTownCreationLightningPhases[0]);
       i++)
    if (kTownCreationLightningPhases[i].composition == composition)
      return &kTownCreationLightningPhases[i];
  return NULL;
}

static bool IsTownCreationLightningComposition(uint16_t composition) {
  const TownCreationLightningPhaseDesc *phase =
      FindTownCreationLightningPhase(composition);
  return phase && phase->phase != kSimEffectPhase_TownCreationGap;
}

typedef struct LightningMiraclePhaseDesc {
  uint16_t composition;
  int16_t strike_y;
  uint8_t phase;
} LightningMiraclePhaseDesc;

static const LightningMiraclePhaseDesc kLightningMiraclePhases[] = {
  { 0xD9E5, 64, kSimEffectPhase_LightningCloud },
  { 0xDA4B, 60, kSimEffectPhase_LightningLead },
  { 0xDAA1, 60, kSimEffectPhase_LightningBranch },
  { 0xDAF7, 64, kSimEffectPhase_LightningImpactA },
  { 0xDB5C, 64, kSimEffectPhase_LightningImpactB },
};

static const LightningMiraclePhaseDesc *FindLightningMiraclePhase(
    uint16_t composition) {
  for (size_t i = 0;
       i < sizeof(kLightningMiraclePhases) / sizeof(kLightningMiraclePhases[0]);
       i++)
    if (kLightningMiraclePhases[i].composition == composition)
      return &kLightningMiraclePhases[i];
  return NULL;
}

bool Sim3D_IsLightningMiracleComposition(uint16_t composition) {
  const LightningMiraclePhaseDesc *desc =
      FindLightningMiraclePhase(composition);
  return desc && desc->phase != kSimEffectPhase_LightningCloud;
}

const char *Sim3D_EffectKindName(SimEffectKind kind) {
  switch (kind) {
    case kSimEffect_None: return "none";
    case kSimEffect_LightningMiracle: return "lightning_miracle";
    case kSimEffect_BlueDragonLightning: return "blue_dragon_lightning";
    case kSimEffect_TownCreationLightning:
      return "town_creation_lightning";
    case kSimEffect_RedDemonFire: return "red_demon_fire";
    case kSimEffect_GroundFire: return "ground_fire";
    case kSimEffect_HouseFire: return "house_fire";
    case kSimEffect_VolcanoFireball: return "volcano_fireball";
    case kSimEffect_VolcanoGroundFire: return "volcano_ground_fire";
  }
  return "unknown";
}

const char *Sim3D_EffectPhaseName(SimEffectPhase phase) {
  switch (phase) {
    case kSimEffectPhase_None: return "none";
    case kSimEffectPhase_LightningCloud: return "lightning_cloud";
    case kSimEffectPhase_LightningLead: return "lightning_lead";
    case kSimEffectPhase_LightningBranch: return "lightning_branch";
    case kSimEffectPhase_LightningImpactA: return "lightning_impact_a";
    case kSimEffectPhase_LightningImpactB: return "lightning_impact_b";
    case kSimEffectPhase_BlueDragonAttack: return "blue_dragon_attack";
    case kSimEffectPhase_BlueDragonBoltA: return "blue_dragon_bolt_a";
    case kSimEffectPhase_BlueDragonBoltB: return "blue_dragon_bolt_b";
    case kSimEffectPhase_BlueDragonBoltC: return "blue_dragon_bolt_c";
    case kSimEffectPhase_TownCreationGap: return "town_creation_gap";
    case kSimEffectPhase_TownCreationBoltA: return "town_creation_bolt_a";
    case kSimEffectPhase_TownCreationBoltB: return "town_creation_bolt_b";
    case kSimEffectPhase_TownCreationBoltC: return "town_creation_bolt_c";
    case kSimEffectPhase_TownCreationBoltD: return "town_creation_bolt_d";
    case kSimEffectPhase_RedDemonAttack: return "red_demon_attack";
    case kSimEffectPhase_RedFireSmall: return "red_fire_small";
    case kSimEffectPhase_RedFireMedium: return "red_fire_medium";
    case kSimEffectPhase_RedFireLarge: return "red_fire_large";
    case kSimEffectPhase_GroundFireA: return "ground_fire_a";
    case kSimEffectPhase_GroundFireB: return "ground_fire_b";
    case kSimEffectPhase_GroundFireC: return "ground_fire_c";
    case kSimEffectPhase_HouseFireA: return "house_fire_a";
    case kSimEffectPhase_HouseFireB: return "house_fire_b";
    case kSimEffectPhase_HouseFireC: return "house_fire_c";
    case kSimEffectPhase_VolcanoFireballA: return "volcano_fireball_a";
    case kSimEffectPhase_VolcanoFireballB: return "volcano_fireball_b";
  }
  return "unknown";
}

const char *Sim3D_EffectColorName(SimEffectColorFamily color) {
  switch (color) {
    case kSimEffectColor_None: return "none";
    case kSimEffectColor_LightningBlue: return "lightning_blue";
    case kSimEffectColor_FireRed: return "fire_red";
    case kSimEffectColor_FireBlue: return "fire_blue";
  }
  return "unknown";
}

const char *Sim3D_EffectGeometryName(SimEffectGeometryKind kind) {
  switch (kind) {
    case kSimEffectGeometry_None: return "none";
    case kSimEffectGeometry_Point: return "point";
    case kSimEffectGeometry_Segment: return "segment";
    case kSimEffectGeometry_Area: return "area";
    case kSimEffectGeometry_Scene: return "scene";
  }
  return "unknown";
}

const char *Sim3D_EffectSpaceName(SimEffectGeometrySpace space) {
  switch (space) {
    case kSimEffectSpace_RecordLocal: return "record_local";
    case kSimEffectSpace_WorldLocal: return "world_local";
    case kSimEffectSpace_Screen: return "screen";
  }
  return "unknown";
}

static bool EffectPhaseVisible(SimEffectPhase phase) {
  switch (phase) {
    case kSimEffectPhase_LightningLead:
    case kSimEffectPhase_LightningBranch:
    case kSimEffectPhase_LightningImpactA:
    case kSimEffectPhase_LightningImpactB:
    case kSimEffectPhase_BlueDragonBoltA:
    case kSimEffectPhase_BlueDragonBoltB:
    case kSimEffectPhase_BlueDragonBoltC:
    case kSimEffectPhase_TownCreationBoltA:
    case kSimEffectPhase_TownCreationBoltB:
    case kSimEffectPhase_TownCreationBoltC:
    case kSimEffectPhase_TownCreationBoltD:
    case kSimEffectPhase_RedFireSmall:
    case kSimEffectPhase_RedFireMedium:
    case kSimEffectPhase_RedFireLarge:
    case kSimEffectPhase_GroundFireA:
    case kSimEffectPhase_GroundFireB:
    case kSimEffectPhase_GroundFireC:
    case kSimEffectPhase_HouseFireA:
    case kSimEffectPhase_HouseFireB:
    case kSimEffectPhase_HouseFireC:
    case kSimEffectPhase_VolcanoFireballA:
    case kSimEffectPhase_VolcanoFireballB:
      return true;
    case kSimEffectPhase_None:
    case kSimEffectPhase_LightningCloud:
    case kSimEffectPhase_BlueDragonAttack:
    case kSimEffectPhase_TownCreationGap:
    case kSimEffectPhase_RedDemonAttack:
      return false;
  }
  return false;
}

static void UpdateEffectLifetime(SimEffectLifetime *lifetime,
                                 uint32_t build_serial,
                                 SimEffectKind kind,
                                 SimEffectPhase phase,
                                 SimEffectColorFamily color_family,
                                 bool visible,
                                 uint16_t world_x, uint16_t world_y,
                                 int16_t height) {
  /* CaptureFrame may be asked for the same immutable producer build by a
   * screenshot or paused redraw. Never turn that into another effect tick. */
  if (lifetime->active && lifetime->last_build_serial == build_serial &&
      lifetime->kind == kind)
    return;

  bool continuous = lifetime->active && lifetime->kind == kind &&
      lifetime->last_build_serial + 1 == build_serial;
  if (!continuous) {
    *lifetime = (SimEffectLifetime){
      .active = true,
      .visible = visible,
      .kind = kind,
      .phase = phase,
      .color_family = color_family,
      .generation = NextEffectGeneration(),
      .pulse_generation = visible ? 1u : 0u,
      .last_build_serial = build_serial,
      .ticks_since_visible = visible ? 0 : UINT16_MAX,
    };
    /* A fresh generation is age zero, so a kind with any launch delay leaves
     * nothing behind on its first build. */
    if (EffectKindTravels(kind) &&
        !EffectTrailStartDelay(kind, lifetime->generation))
      PushEffectTrailSample(lifetime, world_x, world_y, height);
    return;
  }

  lifetime->age_ticks = SaturatingTick(lifetime->age_ticks);
  lifetime->phase_ticks = lifetime->phase == phase
      ? SaturatingTick(lifetime->phase_ticks) : 0;
  if (visible) {
    if (lifetime->visible) {
      lifetime->pulse_ticks = SaturatingTick(lifetime->pulse_ticks);
    } else {
      if (++lifetime->pulse_generation == 0)
        ++lifetime->pulse_generation;
      lifetime->pulse_ticks = 0;
    }
    lifetime->ticks_since_visible = 0;
  } else if (lifetime->pulse_generation) {
    lifetime->pulse_ticks = SaturatingTick(lifetime->pulse_ticks);
    lifetime->ticks_since_visible = lifetime->visible ? 1 :
        SaturatingTick(lifetime->ticks_since_visible);
  } else {
    lifetime->ticks_since_visible = UINT16_MAX;
  }
  lifetime->visible = visible;
  lifetime->phase = phase;
  if (color_family != kSimEffectColor_None)
    lifetime->color_family = color_family;
  lifetime->last_build_serial = build_serial;
  /* Push after the continuity branch so the sample carried into the frame is
   * always the position the caller is publishing this tick. A kind that stops
   * travelling (the fireball landing and becoming ground fire) changes kind
   * too, which fails the continuity test above and clears the path with the
   * rest of the generation. */
  if (EffectKindTravels(kind)) {
    /* Inside the launch delay nothing is retained and nothing needs
     * clearing: the effect is still drawn, only its path is withheld. */
    if (lifetime->age_ticks >=
        EffectTrailStartDelay(kind, lifetime->generation))
      PushEffectTrailSample(lifetime, world_x, world_y, height);
  } else {
    /* Clear the points, not just the count: a reader that trusted the array
     * without the count would otherwise see a stale path. Only when there is
     * something to clear -- most emitters never travel, and this runs for
     * every one of them on every tick. */
    if (lifetime->trail_count) {
      lifetime->trail_count = 0;
      lifetime->trail_skip = 0;
      memset(lifetime->trail, 0, sizeof(lifetime->trail));
    }
  }
}

typedef struct SimEffectCaptureDesc {
  SimEffectKind kind;
  SimEffectPhase phase;
  SimEffectColorFamily color_family;
  SimEffectGeometry geometry;
  uint8_t flags;
} SimEffectCaptureDesc;

static SimEffectGeometry EffectPointGeometry(int16_t x, int16_t y,
                                             int16_t height) {
  return (SimEffectGeometry){
    .kind = kSimEffectGeometry_Point,
    .space = kSimEffectSpace_RecordLocal,
    .data.point = { .x = x, .y = y, .height = height },
  };
}

static SimEffectPhase BlueDragonPhase(uint16_t composition, int16_t *strike_y) {
  *strike_y = 56;
  switch (composition) {
    case kSimComposition_BlueDragonBoltA:
      *strike_y = 52;
      return kSimEffectPhase_BlueDragonBoltA;
    case kSimComposition_BlueDragonBoltB:
      *strike_y = 52;
      return kSimEffectPhase_BlueDragonBoltB;
    case kSimComposition_BlueDragonBoltC:
      return kSimEffectPhase_BlueDragonBoltC;
  }
  return kSimEffectPhase_BlueDragonAttack;
}

static SimEffectPhase RedDemonPhase(uint16_t composition, int16_t *flame_y) {
  *flame_y = 20;
  switch (composition) {
    case 0xE340:
      *flame_y = 18;
      return kSimEffectPhase_RedFireSmall;
    case 0xE35A:
      return kSimEffectPhase_RedFireMedium;
    case 0xE383:
      *flame_y = 22;
      return kSimEffectPhase_RedFireLarge;
  }
  return kSimEffectPhase_RedDemonAttack;
}

static SimEffectPhase GroundFirePhase(uint16_t composition) {
  switch (composition) {
    case 0xE6CA: return kSimEffectPhase_GroundFireA;
    case 0xE6D0: return kSimEffectPhase_GroundFireB;
    case 0xE6D6: return kSimEffectPhase_GroundFireC;
  }
  return kSimEffectPhase_None;
}

static SimEffectPhase HouseFirePhase(uint16_t composition) {
  /* Script $01:A838. These are three complete 16x16 compositions, not a
   * pointer range: the six bytes between each address are part records. */
  switch (composition) {
    case 0xDD2D: return kSimEffectPhase_HouseFireA;
    case 0xDD33: return kSimEffectPhase_HouseFireB;
    case 0xDD39: return kSimEffectPhase_HouseFireC;
  }
  return kSimEffectPhase_None;
}

/* The volcanic eruption that follows the last cleared lair in a town's region.
 * Run 20260818-070141 captures it mid-flight: world records $0F0C-$1016 all
 * carry packed identity $0E01 and run one of three adjacent spawn scripts.
 *
 *   $01:A853  ->  $E7D0 held           tiles $11C/$035, palette 1, two 8x8
 *                                      parts, V-flipped, bounds y 0..16
 *   $01:A857  ->  $E7A6 held           the same two tiles unflipped, bounds
 *                                      y -4..12 (straddling the anchor)
 *   $01:A85B  ->  $DD9F/$DDA5/$DDAB    four ticks each, looping
 *
 * These are three phases of ONE fireball, not three actors. Slot continuity
 * between snap_00_gf20723 and snap_01_gf20744 walks record $0FA4 from $E7A6
 * at world (208,64) to $DD9F at (208,96), and record $1016 from $E7D0 at
 * (80,-16) to $E7A6 at (80,24): same slot, same world_x, increasing world_y.
 *
 * The ground-impact frames need no new art and get none. $DD9F/$DDA5/$DDAB
 * are tiles $086/$088/$08A in palette 1 -- the exact frames $01:A838 draws a
 * burning building with -- re-anchored to the sprite's centre (part x = -8
 * instead of 0) and held four ticks instead of one. They therefore classify
 * into the house fire's own phase family so both share one lighting ramp; the
 * kind stays separate only so a trace can still tell a burning house from
 * burning ground. The $E6CA/$E6D0/$E6D6 ground-fire triple is the third user
 * of those same tiles, in palette 2. */
enum {
  /* Spawn list $0E in the high byte over class $01, exactly as the burning
   * house publishes $0A01. Every eruption record in both captures carries it
   * and nothing else in either capture does. */
  kSimIdentity_VolcanicEruption = 0x0E01,
};

static SimEffectPhase VolcanoFireballPhase(uint16_t composition,
                                           int16_t *center_y) {
  /* Local y of each frame's own centre, from the crawled part bounds. */
  switch (composition) {
    case 0xE7D0:
      *center_y = 8;
      return kSimEffectPhase_VolcanoFireballA;
    case 0xE7A6:
      *center_y = 4;
      return kSimEffectPhase_VolcanoFireballB;
  }
  *center_y = 0;
  return kSimEffectPhase_None;
}

static SimEffectPhase VolcanoGroundFirePhase(uint16_t composition) {
  switch (composition) {
    case 0xDD9F: return kSimEffectPhase_HouseFireA;
    case 0xDDA5: return kSimEffectPhase_HouseFireB;
    case 0xDDAB: return kSimEffectPhase_HouseFireC;
  }
  return kSimEffectPhase_None;
}

SimEffectPhase Sim3D_VolcanoFireballPhase(uint16_t composition) {
  int16_t unused_center_y;
  return VolcanoFireballPhase(composition, &unused_center_y);
}

static bool IsVolcanoFireballComposition(uint16_t composition) {
  int16_t unused_center_y;
  return VolcanoFireballPhase(composition, &unused_center_y) !=
      kSimEffectPhase_None;
}

static SimEffectColorFamily GroundFireColor(
    const SimSourceRecord *source) {
  if (!source) return kSimEffectColor_None;
  /* These are exact live observations, not a palette-colour heuristic. CGRAM
   * is shared and contains both ramps in both captures; it is the palette
   * selected by each emitted OAM part that distinguishes the runtime art. A
   * mixed or absent mask is intentionally unsupported so an ambiguous record
   * cannot receive confidently wrong lighting. */
  if (source->obj_palette_mask == (1u << 1))
    return kSimEffectColor_FireRed;
  if (source->obj_palette_mask == (1u << 2))
    return kSimEffectColor_FireBlue;
  return kSimEffectColor_None;
}

static bool ClassifyEffectSource(const SimFrameData *frame,
                                 const SimSourceRecord *source,
                                 SimEffectCaptureDesc *desc) {
  if (!frame || !source || !desc) return false;

  /* Run 20260803-133014 proves the two creation bolts are world-tier process
   * records: +$0E is $000E and polymorphic +$06 retains script base $A8BB.
   * Requiring both fields lets $E527 keep one lifecycle through authored gaps
   * without turning the same sentinel in cursor lists 40-48 into lightning. */
  if (source->tier == kSimRecordTier_World && source->type == 0x000E &&
      source->record_word06 == 0xA8BB) {
    const TownCreationLightningPhaseDesc *phase =
        FindTownCreationLightningPhase(source->composition);
    if (!phase) return false;
    *desc = (SimEffectCaptureDesc){
      .kind = kSimEffect_TownCreationLightning,
      .phase = (SimEffectPhase)phase->phase,
      .color_family = kSimEffectColor_LightningBlue,
      .geometry = EffectPointGeometry(8, phase->strike_y, 0),
      .flags = kSimEffectFlag_RecordLifecycle,
    };
    return true;
  }

  if (source->tier != kSimRecordTier_World) return false;

  /* The scripted burning-house actors use class byte $01 and retain spawn
   * list $0A in the adjacent high byte, which the captured +$0E identity
   * publishes as $0A01. Requiring that packed identity as well as one of the
   * three exact $A838 frames avoids classifying unrelated list-10 setup art
   * or another class-$01 town actor as fire. */
  SimEffectPhase house_fire_phase = HouseFirePhase(source->composition);
  if (source->type == 0x0A01 &&
      house_fire_phase != kSimEffectPhase_None) {
    *desc = (SimEffectCaptureDesc){
      .kind = kSimEffect_HouseFire,
      .phase = house_fire_phase,
      .color_family = kSimEffectColor_FireRed,
      .geometry = EffectPointGeometry(8, 16, 0),
      .flags = kSimEffectFlag_RecordLifecycle,
    };
    return true;
  }

  /* The eruption family. Requiring the packed identity as well as an exact
   * authored frame keeps unrelated list-$0E art out, and keeps the fireball's
   * own two frames from being read as some other actor's fire. */
  if (source->type == kSimIdentity_VolcanicEruption) {
    SimEffectPhase ground_phase =
        VolcanoGroundFirePhase(source->composition);
    if (ground_phase != kSimEffectPhase_None) {
      *desc = (SimEffectCaptureDesc){
        .kind = kSimEffect_VolcanoGroundFire,
        .phase = ground_phase,
        .color_family = kSimEffectColor_FireRed,
        /* Ground contact of a centre-anchored 16x16 frame. The burning house
         * uses (8,16) because its identical art is anchored at the corner. */
        .geometry = EffectPointGeometry(0, 16, 0),
        .flags = kSimEffectFlag_RecordLifecycle,
      };
      return true;
    }
    int16_t center_y;
    SimEffectPhase air_phase =
        VolcanoFireballPhase(source->composition, &center_y);
    if (air_phase != kSimEffectPhase_None) {
      *desc = (SimEffectCaptureDesc){
        .kind = kSimEffect_VolcanoFireball,
        .phase = air_phase,
        .color_family = kSimEffectColor_FireRed,
        /* Attached to the projectile flight plane its object classification
         * already uses, so the light and the trail sit on the blob rather
         * than on the ground beneath it. */
        .geometry = EffectPointGeometry(0, center_y,
                                        kSimVirtualHeight_Flying),
        .flags = kSimEffectFlag_RecordLifecycle,
      };
      return true;
    }
    return false;
  }

  bool miracle_lifecycle = frame->miracle_kind == 1 &&
      (frame->miracle_user_active || frame->miracle_posted_active);
  if (source->type == 0x02 && miracle_lifecycle) {
    const LightningMiraclePhaseDesc *phase =
        FindLightningMiraclePhase(source->composition);
    if (!phase) return false;
    *desc = (SimEffectCaptureDesc){
      .kind = kSimEffect_LightningMiracle,
      .phase = (SimEffectPhase)phase->phase,
      .color_family = kSimEffectColor_LightningBlue,
      .geometry = EffectPointGeometry(8, phase->strike_y, 0),
      .flags =
          (frame->miracle_user_active ? kSimEffectFlag_UserLifecycle : 0) |
          (frame->miracle_posted_active ?
              kSimEffectFlag_PostedLifecycle : 0) |
          (frame->miracle_visual_complete ?
              kSimEffectFlag_VisualComplete : 0) |
          (frame->miracle_actor_done ? kSimEffectFlag_ActorDone : 0),
    };
    return true;
  }

  if (source->type == kSimRecordClass_BlueDragon &&
      source->semantic_state == kSimRecordState_BlueDragonStrike) {
    int16_t strike_y;
    SimEffectPhase phase = BlueDragonPhase(source->composition, &strike_y);
    *desc = (SimEffectCaptureDesc){
      .kind = kSimEffect_BlueDragonLightning,
      .phase = phase,
      .color_family = kSimEffectColor_LightningBlue,
      .geometry = EffectPointGeometry(8, strike_y, 0),
      .flags = kSimEffectFlag_RecordLifecycle,
    };
    return true;
  }

  if (source->type == kSimRecordClass_RedDemon &&
      source->semantic_state >= kSimRecordState_RedDemonAttackFirst &&
      source->semantic_state <= kSimRecordState_RedDemonAttackLast) {
    int16_t flame_y;
    SimEffectPhase phase = RedDemonPhase(source->composition, &flame_y);
    *desc = (SimEffectCaptureDesc){
      .kind = kSimEffect_RedDemonFire,
      .phase = phase,
      .color_family = kSimEffectColor_FireRed,
      /* Red Demon attack art is attached to the class's proven 24px flight
       * plane. Renderer height scaling is applied later from the FrameSlot. */
      .geometry = EffectPointGeometry(
          8, flame_y, kSimVirtualHeight_Flying),
      .flags = kSimEffectFlag_RecordLifecycle,
    };
    return true;
  }

  SimEffectPhase fire_phase = GroundFirePhase(source->composition);
  if (fire_phase != kSimEffectPhase_None) {
    *desc = (SimEffectCaptureDesc){
      .kind = kSimEffect_GroundFire,
      .phase = fire_phase,
      .color_family = GroundFireColor(source),
      .geometry = EffectPointGeometry(8, 8, 0),
      .flags = kSimEffectFlag_RecordLifecycle,
    };
    return true;
  }
  return false;
}

/* Presentation arc for the eruption fireball. The contract, the constants and
 * the reasoning live with kSimEruptionArcApexDivisor in the header; what
 * belongs here is the measurement it rests on.
 *
 * There is no authentic altitude in this family to recover. Run
 * 20260818-073455 settles both halves of that: the drawn position is exactly
 * `world - camera` (verified against the live camera at (140,110) in run
 * 20260818-073137, where the one visible sprite lands within a pixel of
 * `world_y - camera_y` and four pixels away from any reading that adds a
 * height), and the record's own +$00 is the animation frame timer -- it
 * decrements once per game frame and cycles +1..+4 on the ground fire's
 * authored four-tick frames. So the height is supplied by the enhanced view,
 * which is exactly why this is an explicit presentation stage rather than a
 * classified plane in Sim3D_ClassifyObject.
 *
 * +$1C, the per-tick map velocity, is what named the ROM's three phases:
 *
 *   -8   the crater jet at map column 144, climbing up-map (away from the
 *        camera) as it is ejected
 *   +8   a fireball raining back onto the town: it always enters at y = -16
 *        and descends at constant speed to its landing row
 *    0   a record staged offscreen above the map, waiting out its +$22
 *        release countdown
 *
 * It is no longer what the arc is anchored on. Velocity says which phase a
 * record is in but not where it is going, so an arc keyed on it had to guess
 * the landing and converge onto it -- the sideways lerp. The script says
 * where it is going outright, so the arc is anchored on the landing itself
 * and the phases are simply not drawn: the staging row (a negative y) is the
 * only thing still read off the record's position, and only to know that the
 * landing column is now knowable. */

/* Operand bytes consumed by each class-$01 script command, from the handler
 * disassembly (table $01:CD6F, entries holding target-1). Commands $01-$04 are
 * the cardinals, $05-$08 and $0C/$0D select a visual, $09 waits, $0A ends,
 * $0B jumps, $0E arms the speed modifier, $0F lands, $10 sets a cell position
 * and $11 traps. */
static const uint8_t kEruptionScriptOperands[18] = {
  0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 2, 0, 0, 1, 0, 2, 1,
};

enum {
  kEruptionScriptCmd_Down = 0x03,
  kEruptionScriptCmd_End = 0x0A,
  kEruptionScriptCmd_Jump = 0x0B,
  kEruptionScriptCmd_Wait = 0x09,
  kEruptionScriptCmd_Land = 0x0F,
  kEruptionScriptCmd_SetPosition = 0x10,
  kEruptionScriptCmd_Terminator = 0x7F,
  /* One command runs per frame and every measured fall is under fifty, so a
   * walk this long has met a jump loop or a mis-set cursor rather than a
   * fireball. Bounded because this runs on captured state that a corrupt
   * record could point anywhere. */
  kEruptionScriptWalkLimit = 512,
  /* Map pixels a $03 command descends: velocity 1 scaled by the $FF speed
   * modifier is 8, held for the two frames $CE2A leaves in +$1E. */
  kEruptionScriptDownPixels = 16,
};

/* Sign-extended cell coordinate operand of command $10, in map pixels: the
 * handler at $01:CEC0 sign-extends each byte and shifts it left four. */
static int16_t EruptionScriptCell(uint8_t operand) {
  int value = operand & 0x80 ? (int)operand - 256 : (int)operand;
  return (int16_t)(value * 16);
}

SimEruptionFlightPlan SimEruptionScript_ResolveFlight(
    SimEruptionScriptFetch fetch, void *context, uint16_t base,
    uint16_t cursor, int wait_frames) {
  SimEruptionFlightPlan plan = {0};
  if (!fetch) return plan;

  /* Forward from the cursor to the landing command. This is the half that
   * matters and the half that always answers: a straight run with no replay
   * of anything already executed. It collects the descent left, and -- while
   * the staging teleport is still ahead, which is the whole climb -- where
   * the fireball is going to end up. */
  uint16_t at = cursor;
  int descent = 0, landed = 0;
  /* A wait already in progress is counted from the record's live +$22, not
   * from the script: the cursor has already stepped past the $09, so the
   * command is not on the walk at all and its remaining frames are only
   * knowable from the record. Measured on $0FA4 -- cursor parks at $D349 for
   * the whole 76-frame countdown while +$22 ticks down. */
  int frames = wait_frames > 0 ? wait_frames : 0;
  for (int step = 0; step < kEruptionScriptWalkLimit; step++) {
    uint8_t command = fetch(context, at++);
    if (command == kEruptionScriptCmd_Land) { landed = 1; break; }
    if (command == kEruptionScriptCmd_Terminator ||
        command >= sizeof(kEruptionScriptOperands) ||
        command == kEruptionScriptCmd_End ||
        command == kEruptionScriptCmd_Jump)
      return (SimEruptionFlightPlan){0};
    if (command == kEruptionScriptCmd_Wait) {
      /* A wait NOT yet reached runs for its whole operand. Counting it as one
       * frame would compress the countdown that is most of the flight. */
      frames += fetch(context, at) | (fetch(context, (uint16_t)(at + 1)) << 8);
    } else {
      frames += 1;
    }
    if (command == kEruptionScriptCmd_Down) {
      descent += kEruptionScriptDownPixels;
    } else if (command == kEruptionScriptCmd_SetPosition) {
      int16_t x = EruptionScriptCell(fetch(context, at));
      int16_t y = EruptionScriptCell(fetch(context, (uint16_t)(at + 1)));
      if (y < 0) {
        /* The staging teleport. Everything before it is the climb, whose
         * descent count belongs to no fall, so the tally restarts here. */
        plan.landing_x = x;
        plan.entry_y = y;
        plan.landing_valid = 1;
        descent = 0;
      }
    }
    at = (uint16_t)(at + kEruptionScriptOperands[command]);
  }
  if (!landed) return (SimEruptionFlightPlan){0};
  plan.fall_pixels = descent;
  plan.frames_to_land = frames;
  if (plan.landing_valid)
    plan.landing_y = (int16_t)(plan.entry_y + descent);
  plan.valid = 1;

  /* Backward from the base: the last position command before the cursor that
   * put the actor ON the map is the crater mouth. Best-effort by design --
   * the walk stops at the jump that makes the script loop, so a record on a
   * later pass simply has no crater here and the arc falls back to the one it
   * learned by watching. Failing this must not cost the record its descent. */
  at = base;
  for (int step = 0; step < kEruptionScriptWalkLimit && at != cursor; step++) {
    uint8_t command = fetch(context, at++);
    if (command == kEruptionScriptCmd_Terminator ||
        command >= sizeof(kEruptionScriptOperands) ||
        command == kEruptionScriptCmd_Jump)
      return plan;
    if (command == kEruptionScriptCmd_SetPosition) {
      int16_t x = EruptionScriptCell(fetch(context, at));
      int16_t y = EruptionScriptCell(fetch(context, (uint16_t)(at + 1)));
      if (y >= 0) {
        plan.crater_x = x;
        plan.crater_y = y;
        plan.crater_valid = 1;
      }
    }
    at = (uint16_t)(at + kEruptionScriptOperands[command]);
  }
  if (at != cursor) plan.crater_valid = 0;
  return plan;
}


typedef struct SimProjectileArc {
  bool active;
  uint32_t last_serial;
  /* Published to the object and the effect for this build. */
  int16_t height;
  int16_t offset_x, offset_y;
  int16_t travel_x, travel_y, travel_height;
  uint8_t hidden;

  /* One throw, from the crater the script launched this fireball out of to
   * the cell the script lands it on. Snapshotted while the script can still
   * see its own staging teleport -- which is the climb -- and then held,
   * because once the record is descending the walk cannot see it any more.
   * Held per record because the fountain has dozens in the air at once and
   * each is at a different point of its own curve. */
  uint8_t flying;
  int16_t to_x, to_y;
  int16_t entry_y;
  int32_t total_frames;
  int32_t apex;
} SimProjectileArc;

static SimProjectileArc s_projectile_arc[kActRaiserSimWorldRecordCount];

/* Is this frame actually being presented as a projected town?
 *
 * The view says which presentation the frame is eligible for; the master
 * switch says whether it is running. Every stage that alters what the player
 * sees needs BOTH, because a stage that changes what the flat view shows is a
 * bug -- so they share one predicate rather than restating the pair and
 * trusting a comment to keep them together. */
static bool SimFrameIsProjected(const SimFrameData *dst) {
  return dst->master_enabled && dst->view == kSimView_Enhanced;
}

/* AR_ERUPT_OFF=1 switches the whole eruption presentation off, leaving every
 * fireball on the ROM's own flat path.
 *
 * ONE switch covering BOTH passes -- the arc that effect capture steps and the
 * arc that object capture applies -- because a half-disabled stage answers no
 * question. It exists for two of them. Visually it separates "the emitter is
 * not running" from "the emitter is running and I dislike it", which a
 * screenshot cannot. And it is what `tools/erupt_ab.sh` toggles to prove the
 * presentation never moves a record: same binary, same save, same replayed
 * input, one flag, and the WRAM trace has to come back byte-identical.
 *
 * Read once. The environment does not change under a run, and the harness
 * sets it per process rather than per frame. */
static bool EruptionPresentationDisabled(void) {
  static int off = -1;
  if (off < 0) off = getenv("AR_ERUPT_OFF") ? 1 : 0;
  return off != 0;
}

/* The fountain belongs to the projected town and to nothing else. Anything
 * presenting the ROM's own framebuffer -- the enhanced town switched off, the
 * picker, the authentic fallback, world navigation, no town at all -- gets the
 * ROM's own flat path, because there it IS the picture rather than a
 * stylisation of it. */
static SimEruptionPath EruptionPathForFrame(const SimFrameData *dst) {
  return SimFrameIsProjected(dst) && !EruptionPresentationDisabled()
      ? kSimEruptionPath_Ballistic
      : kSimEruptionPath_Authentic;
}

/* Where this town's fireballs are thrown from, in authentic map pixels.
 *
 * The script authors it, so this is only the fallback for a record whose
 * backward walk could not be replayed -- and it exists because a fountain
 * where some fireballs launch and others do not is worse than one launched
 * from a crater learned a frame late. Learned from the event itself rather
 * than hardcoded: the crater is a property of whichever town is erupting. */
typedef struct SimEruptionSource {
  bool valid;
  int16_t x, y;
} SimEruptionSource;

static SimEruptionSource s_eruption_source;

/* Where the renderer drew the crater mouth on the previous frame, and how
 * high above the map plane it put it. This is the launch point when it is
 * available; the derived kSimEruptionCraterLift/Drop are the fallback. */
typedef struct SimEruptionMouth {
  bool valid;
  int16_t x, y, height;
} SimEruptionMouth;

static SimEruptionMouth s_eruption_mouth;

static atomic_uint_fast64_t s_eruption_mouth_publication;

void SimRenderMetadata_SetEruptionCraterAnchor(
    uint8_t town, bool valid, int16_t map_x, int16_t map_y, int16_t height) {
  const uint64_t packed = (uint16_t)map_x | ((uint64_t)(uint16_t)map_y << 16) |
      ((uint64_t)(uint16_t)height << 32) | ((uint64_t)town << 48) |
      ((uint64_t)valid << 56);
  atomic_store_explicit(&s_eruption_mouth_publication, packed, memory_order_release);
}

static void CaptureEruptionCraterAnchor(uint8_t town) {
  const uint64_t packed = atomic_load_explicit(&s_eruption_mouth_publication, memory_order_acquire);
  s_eruption_mouth = (SimEruptionMouth){
    .valid = (packed >> 56) && town && (uint8_t)(packed >> 48) == town,
    .x = (int16_t)packed, .y = (int16_t)(packed >> 16), .height = (int16_t)(packed >> 32),
  };
}

/* Which rule produced the positions currently retained in the trails. */
static SimEruptionPath s_published_path = kSimEruptionPath_Authentic;

/* The town whose fireball arcs and crater are currently held. Both are
 * town-scoped: the crater is learned from whichever town is erupting, so
 * carrying it into another town would launch that town's fireballs out of a
 * volcano it does not have. */
static uint8_t s_arc_town;


/* Advance one record's throw for this build and return its height above the
 * map plane. Idempotent when the same immutable build is captured twice, so
 * the object pass can read what the effect pass stepped. */
static int16_t UpdateProjectileArc(const SimSourceRecord *source,
                                   uint32_t build_serial) {
  int index = RecordIndex(source->record_address, true);
  if (index < 0) return 0;
  SimProjectileArc *arc = &s_projectile_arc[index];
  if (arc->active && arc->last_serial == build_serial) return arc->height;

  const SimEruptionFlightPlan *plan = &source->flight;
  const int16_t world_x = (int16_t)source->world_x;
  const int16_t world_y = (int16_t)source->world_y;

  /* Keep the learned crater current for records whose own backward walk
   * cannot be replayed. */
  if (plan->crater_valid)
    s_eruption_source =
        (SimEruptionSource){ true, plan->crater_x, plan->crater_y };

  int16_t crater_x = plan->crater_valid ? plan->crater_x
                                        : s_eruption_source.x;
  int16_t crater_y = plan->crater_valid ? plan->crater_y
                                        : s_eruption_source.y;
  bool have_crater = plan->crater_valid || s_eruption_source.valid;

  /* The volcano's MOUTH, not the map cell it stands on -- and read live on
   * every build rather than snapshotted with the rest of the throw. The mouth
   * moves whenever the camera does, because the renderer reports it leaned;
   * a launch point frozen at the moment a throw opened would leave every
   * fireball already in the air trailing back to where the crater used to be
   * the instant the player panned. The derived offsets are the fallback for a
   * frame that drew no mountains. */
  const int16_t from_x = s_eruption_mouth.valid ? s_eruption_mouth.x
                                                : crater_x;
  const int16_t from_y = s_eruption_mouth.valid
      ? s_eruption_mouth.y : (int16_t)(crater_y + kSimEruptionCraterDrop);
  const int32_t from_height = s_eruption_mouth.valid
      ? s_eruption_mouth.height : kSimEruptionCraterLift;

  /* Where this fireball is going: read out of the script while the staging
   * teleport is still ahead of the cursor, which is the crater placement and
   * the whole climb, and held from that snapshot afterwards -- once the
   * teleport has executed the walk cannot see it any more. */
  int16_t to_x = 0, to_y = 0, entry_y = 0;
  bool have_to = false;
  if (plan->valid && plan->landing_valid) {
    to_x = plan->landing_x;
    to_y = plan->landing_y;
    entry_y = plan->entry_y;
    have_to = true;
  } else if (arc->flying) {
    to_x = arc->to_x;
    to_y = arc->to_y;
    entry_y = arc->entry_y;
    have_to = true;
  }

  /* Is this record actually in the event, rather than parked out of play?
   *
   * It cannot be decided from the plan: a parked record's script still walks
   * to a landing, so it resolves a perfectly good flight while sitting at
   * (640,640) waiting to be dealt in. Position is the answer -- an eruption
   * fireball is only ever in the crater column on its way up or in its
   * landing column on its way down, and the parking spot is neither. */
  bool in_play = plan->valid && have_crater && have_to &&
      ((world_x == crater_x && world_y <= crater_y) ||
       (world_x == to_x && world_y >= entry_y && world_y <= to_y));

  int32_t remaining = plan->frames_to_land;

  /* Open a throw on entering play, on a new destination, or whenever the
   * clock runs backwards -- which is the script looping onto its next cycle
   * with the same landing. The clock is monotone within one throw, so that
   * last test is the whole continuity check. */
  if (in_play && (!arc->flying || arc->to_x != to_x || arc->to_y != to_y ||
                  remaining > arc->total_frames)) {
    arc->to_x = to_x;
    arc->to_y = to_y;
    arc->entry_y = entry_y;
    arc->total_frames = remaining > 0 ? remaining : 1;
    /* Sized by the time it has to fill, not by the ground it has to cover:
     * with gravity fixed, apex = T^2 / k. See the header. */
    arc->apex = arc->total_frames * arc->total_frames /
        kSimEruptionArcGravityDivisor;
    if (arc->apex < kSimEruptionArcApexMin) arc->apex = kSimEruptionArcApexMin;
    if (arc->apex > kSimEruptionArcApexMax) arc->apex = kSimEruptionArcApexMax;
    arc->flying = 1;
    /* AR_ERUPTDBG=1: one line per throw. This is the question a screenshot
     * cannot settle -- how many fireballs got an arc, over what time, and
     * between which two points. */
    { static int dbg = -1;
      if (dbg < 0) dbg = getenv("AR_ERUPTDBG") ? 1 : 0;
      if (dbg)
        RuntimeLog_Printf("[erupt] throw rec=$%04X (%d,%d)+%d -> (%d,%d) "
                "frames=%d apex=%d\n", source->record_address,
                from_x, from_y, (int)from_height,
                arc->to_x, arc->to_y, (int)arc->total_frames,
                (int)arc->apex);
    }
  }
  if (!in_play) arc->flying = 0;

  arc->offset_x = 0;
  arc->offset_y = 0;
  arc->travel_x = 0;
  arc->travel_y = 0;
  arc->travel_height = 0;
  arc->hidden = 0;
  int32_t height = 0;

  if (!arc->flying) {
    /* Parked out of play, or a script that did not resolve. Withheld rather
     * than left on the flat path, where the ROM's staging reads as a fireball
     * dropping out of the sky. */
    arc->hidden = 1;
  } else {
    const int32_t total = arc->total_frames > 0 ? arc->total_frames : 1;
    int32_t elapsed = total - remaining;
    if (elapsed < 0) elapsed = 0;
    if (elapsed > total) elapsed = total;

    /* Uniform travel along the ground track, exactly as a thrown thing has --
     * and note this is the curve's OWN position, not a correction applied to
     * the record's. The record teleports sideways and then drops; pulling it
     * back toward the crater by a decaying offset is the lerp this replaces.
     *
     * Because the clock spans the countdown as well as the two moving
     * phases, the fireball keeps travelling while the ROM has it parked, and
     * never has to be hidden and brought back at the top of its arc. */
    int32_t x = from_x + (arc->to_x - from_x) * elapsed / total;
    int32_t y = from_y + (arc->to_y - from_y) * elapsed / total;
    arc->offset_x = (int16_t)(x - world_x);
    arc->offset_y = (int16_t)(y - world_y);

    /* The mouth's own altitude, decaying to the ground over the flight, plus
     * the throw's parabola on top. Zero at the landing frame by construction,
     * whatever the crater lift is, so the ground fire can never appear where
     * the fireball was not. */
    height = from_height * (total - elapsed) / total +
        4 * arc->apex * elapsed * (total - elapsed) / ((int32_t)total * total);

    /* The tangent, per unit of flight, for the renderer to rotate art onto. */
    arc->travel_x = (int16_t)(arc->to_x - from_x);
    arc->travel_y = (int16_t)(arc->to_y - from_y);
    arc->travel_height = (int16_t)(
        4 * arc->apex * (total - 2 * elapsed) / total - from_height);
  }

  arc->height = (int16_t)height;
  arc->active = true;
  arc->last_serial = build_serial;
  return arc->height;
}

static void ResetProjectileArcs(void) {
  atomic_store_explicit(&s_eruption_mouth_publication, 0, memory_order_release);
  memset(s_projectile_arc, 0, sizeof(s_projectile_arc));
  s_eruption_source = (SimEruptionSource){0};
  s_arc_town = 0;
  s_published_path = kSimEruptionPath_Authentic;
}

/* The retained path holds PUBLISHED visual positions, so when the rule that
 * produces them changes the stored curve stops describing one continuous
 * flight: half of it would be authentic map positions and half crater-offset
 * ones, and a renderer would smear a tail between the two. Drop it and let it
 * refill under the new rule. */
static void ClearEffectTrails(void) {
  for (size_t i = 0;
       i < sizeof(s_effect_lifetimes) / sizeof(s_effect_lifetimes[0]); i++) {
    s_effect_lifetimes[i].trail_count = 0;
    s_effect_lifetimes[i].trail_skip = 0;
    memset(s_effect_lifetimes[i].trail, 0,
           sizeof(s_effect_lifetimes[i].trail));
  }
}

static void CaptureEffectInstances(SimFrameData *dst) {
  SimEruptionPath path = EruptionPathForFrame(dst);
  if (path != s_published_path) {
    ClearEffectTrails();
    s_published_path = path;
  }
  dst->effect_metadata_valid = dst->metadata_valid;
  dst->effect_count = 0;
  dst->effect_visible_count = 0;
  dst->effect_overflow_count = 0;

  if (!dst->metadata_valid) {
    /* Source identity is no longer trustworthy. Retire every tracker rather
     * than accidentally joining a later valid record to an old generation. */
    ClearEffectLifetimes();
    return;
  }
  for (uint8_t i = 0; i < dst->source_count; i++) {
    const SimSourceRecord *source = &dst->sources[i];
    SimEffectCaptureDesc desc;
    if (!ClassifyEffectSource(dst, source, &desc)) continue;

    /* The eruption fireball's altitude and launch offset are supplied by the
     * presentation arc, not by its classification: there is no authentic
     * height to classify, and the authentic strategy deliberately has none. */
    int16_t arc_offset_x = 0, arc_offset_y = 0;
    int16_t travel_x = 0, travel_y = 0, travel_height = 0;
    uint8_t travel_valid = 0;
    bool arc_hidden = false;
    if (desc.kind == kSimEffect_VolcanoFireball) {
      /* Advance unconditionally -- this is the one pass that visits every
       * classified fireball whether or not it produced a billboard, so it is
       * where the flight model has to be stepped. Applying it is the part the
       * view decides. */
      int16_t arc_height = UpdateProjectileArc(source, dst->build_serial);
      int arc_index = RecordIndex(source->record_address, true);
      if (path == kSimEruptionPath_Ballistic && arc_index >= 0) {
        desc.geometry.data.point.height = arc_height;
        arc_offset_x = s_projectile_arc[arc_index].offset_x;
        arc_offset_y = s_projectile_arc[arc_index].offset_y;
        arc_hidden = s_projectile_arc[arc_index].hidden != 0;
        travel_x = s_projectile_arc[arc_index].travel_x;
        travel_y = s_projectile_arc[arc_index].travel_y;
        travel_height = s_projectile_arc[arc_index].travel_height;
        travel_valid = s_projectile_arc[arc_index].flying;
      }
    }
    /* A queued fireball has not launched. It emits no light and leaves no
     * trail, exactly as it draws no sprite. */
    if (arc_hidden) continue;

    int record_index = EffectLifetimeIndex(source);
    if (record_index < 0) continue;
    bool visible = EffectPhaseVisible(desc.phase);
    SimEffectLifetime *lifetime = &s_effect_lifetimes[record_index];
    s_effect_lifetimes_used = true;
    UpdateEffectLifetime(lifetime, dst->build_serial, desc.kind,
                         desc.phase, desc.color_family, visible,
                         (uint16_t)(source->world_x + arc_offset_x),
                         (uint16_t)(source->world_y + arc_offset_y),
                         desc.geometry.data.point.height);

    SimEffectInstance effect = {
      .generation = lifetime->generation,
      .pulse_generation = lifetime->pulse_generation,
      .record_address = source->record_address,
      .composition = source->composition,
      .world_x = (uint16_t)(source->world_x + arc_offset_x),
      .world_y = (uint16_t)(source->world_y + arc_offset_y),
      .age_ticks = lifetime->age_ticks,
      .phase_ticks = lifetime->phase_ticks,
      .pulse_ticks = lifetime->pulse_ticks,
      .ticks_since_visible = lifetime->ticks_since_visible,
      .geometry = desc.geometry,
      .trail_count = lifetime->trail_count,
      .travel_x = travel_x,
      .travel_y = travel_y,
      .travel_height = travel_height,
      .travel_valid = travel_valid,
      .source_index = i,
      .kind = desc.kind,
      .phase = desc.phase,
      .color_family = lifetime->color_family,
      .flags = desc.flags | (visible ? kSimEffectFlag_Visible : 0),
    };
    if (lifetime->trail_count)
      memcpy(effect.trail, lifetime->trail, sizeof(effect.trail));
    if (visible && dst->effect_visible_count != UINT8_MAX)
      dst->effect_visible_count++;
    if (dst->effect_count < kSimMaxEffectInstances) {
      dst->effects[dst->effect_count++] = effect;
    } else {
      if (dst->effect_overflow_count != UINT8_MAX)
        dst->effect_overflow_count++;
      dst->effect_metadata_valid = false;
    }
  }

  /* Outer lifecycle words and enemy states can outlast their visible actors.
   * Retire every slot absent from this immutable producer build, so immediate
   * record reuse cannot inherit an old kind or generation. */
  for (size_t i = 0;
       i < sizeof(s_effect_lifetimes) / sizeof(s_effect_lifetimes[0]); i++) {
    SimEffectLifetime *lifetime = &s_effect_lifetimes[i];
    if (lifetime->active &&
        lifetime->last_build_serial != dst->build_serial)
      memset(lifetime, 0, sizeof(*lifetime));
  }
}

static bool IsNapperPluckComposition(uint16_t composition) {
  return composition == 0xE71B || composition == 0xE73A ||
      composition == 0xE75E;
}

SimObjectClassification Sim3D_ClassifyObject(
    uint8_t tier, uint16_t type, uint16_t semantic_state,
    uint16_t record_address, uint16_t composition) {
  SimObjectClassification result = { kSimHeightClass_None, 0, 0 };

  /* Cursors are painted onto the selected map square in every tier, and stay
   * outside the height system entirely. Class $11 is the town position
   * controller that emits the $D233-$D302 family, but $D993 arrives on a
   * class-$09 record, so the composition remains the sole discriminator. */
  if (IsMapPlaneCursorComposition(composition)) {
    result.height_class = kSimHeightClass_MapPlane;
    result.traits = kSimObjectTrait_MapPlane | kSimObjectTrait_NoShadow |
        kSimObjectTrait_SelectionOverlay;
    return result;
  }
  /* The $0504 initializer creates world process-$000E town-creation bolts.
   * Their coordinates and art are authored against the town ground just like
   * the building-zap family. Exact composition starts only: the bytes between
   * $E9CC and $EAEC are part records, not additional identities. The effect
   * classifier separately requires raw +$06 == $A8BB for lifecycle identity. */
  if (IsTownCreationLightningComposition(composition)) {
    result.height_class = kSimHeightClass_GroundEffect;
    result.traits = kSimObjectTrait_RecordOriginAnchor |
        kSimObjectTrait_NoShadow;
    return result;
  }
  /* Fixed records are screen-relative UI/effects; they never gain a height,
   * an anchor policy, or a shadow unless an exact ground-owned family above
   * says otherwise. */
  if (tier != kSimRecordTier_World) return result;

  /* Composition overrides come first because a classified state can leave the
   * record class's default plane (Napper plucking, Blue Dragon zapping). */
  if (record_address == kActRaiserWram_SimAngelArrowRecord ||
      IsAngelArrowComposition(composition)) {
    result.height_class = kSimHeightClass_FlyingProjectile;
    result.virtual_height = kSimVirtualHeight_Flying;
    result.traits = kSimObjectTrait_RecordOriginAnchor |
        kSimObjectTrait_NoShadow;
    return result;
  }
  if (IsBuildingZapComposition(composition)) {
    /* Lightning and struck-ground effects belong to the target tile, not to
     * the flying record that requested them. */
    result.height_class = kSimHeightClass_GroundEffect;
    result.traits = kSimObjectTrait_RecordOriginAnchor |
        kSimObjectTrait_NoShadow;
    return result;
  }
  if (GroundFirePhase(composition) != kSimEffectPhase_None) {
    result.height_class = kSimHeightClass_GroundEffect;
    result.traits = kSimObjectTrait_NoShadow;
    return result;
  }
  if (HouseFirePhase(composition) != kSimEffectPhase_None) {
    result.height_class = kSimHeightClass_GroundEffect;
    result.traits = kSimObjectTrait_NoShadow;
    return result;
  }
  /* Eruption ground fire. Same plane and policy as every other fire that
   * burns on the map; the composition triple is the only thing that differs
   * from the burning house above. */
  if (VolcanoGroundFirePhase(composition) != kSimEffectPhase_None) {
    result.height_class = kSimHeightClass_GroundEffect;
    result.traits = kSimObjectTrait_NoShadow;
    return result;
  }
  /* A fireball still in the air. Terrain must neither raise it nor hide it,
   * which is exactly kSimHeightClass_FlyingProjectile -- the class the angel
   * arrow already uses and TestTerrainHeightClassPredicates already pins. Its
   * art is centred on the record origin, so it keeps the record's own
   * placement instead of being re-anchored to a foot it does not have. */
  if (IsVolcanoFireballComposition(composition)) {
    result.height_class = kSimHeightClass_FlyingProjectile;
    result.virtual_height = kSimVirtualHeight_Flying;
    /* Overhead, because a thrown fireball is physically above the town and
     * must not be run through the terrain/depth split at all. Without it the
     * billboard is banded by the voxel renderer: the band is chosen from a
     * GROUND position the fireball is nowhere near -- it is up in the air --
     * so it is placed by the wrong depth and drawn once for every band it
     * happens to qualify for, which is where the doubled fireballs came
     * from. Overhead art takes no terrain split and no depth filter, so it is
     * drawn exactly once, in one pass, and terrain can never occlude it. */
    result.traits = kSimObjectTrait_RecordOriginAnchor |
        kSimObjectTrait_NoShadow | kSimObjectTrait_Overhead;
    return result;
  }
  /* Town status and thought bubbles. The ROM draws them at the owning
   * structure's record cell, which projects to the building's FOOT -- so they
   * need both the structure's own height and a pass the building cannot
   * occlude. Fixed-tier art in the same range is menu furniture and keeps the
   * flat treatment.
   *
   * The range is not uniform, and the object catalog's "$D32B-$D6xx" label
   * hides that. Crawling the ROM's own composition table (tools/
   * sim_object_catalog.py crawl) reports 79 entries in it: 75 are the 16x16
   * bubbles, and FOUR are 64x64 eight-part selector squares of exactly the
   * shape the $D233-$D302 cursor family uses. Those lie ON the map and must
   * not be lifted or promoted overhead, and IsMapPlaneCursorComposition does
   * not reach them, so they are excluded by address here.
   *
   * Note the catalog's "$D4F6/$D4F8/$D4FA destroyed-house marker" is NOT a
   * composition triple: those are bank-$03 step-PROGRAM addresses held in a
   * record's visual slot. They have nothing to do with bank-$01 composition
   * numbering, and $D4FA in this table is one of the selector squares. */
  if (tier == kSimRecordTier_World &&
      IsTownStatusBubbleComposition(composition)) {
    result.height_class = kSimHeightClass_Grounded;
    result.traits = kSimObjectTrait_RecordOriginAnchor |
        kSimObjectTrait_NoShadow | kSimObjectTrait_Overhead |
        kSimObjectTrait_StructureOverlay;
    return result;
  }
  /* Miracle cloud family. $D9E5 is the cloud alone; $DA4B/$DAA1/$DAF7/$DB5C
   * extend it with a lightning bolt and $DC77/$DBC1/$DC1C/$DCD2 with rain
   * streaks, so one composition's art already spans cloud to ground. $DA22 is
   * the ROM's own shadow ellipse, drawn 40-72px below the shared anchor by a
   * co-located record. Lifting any of them would detach the strike from the
   * ground, and a foot anchor would shift the cloud against its own shadow,
   * so the whole family keeps the ROM's record-origin placement and supplies
   * its own shadow art. */
  if (CompositionIn(composition, 0xD9E5, 0xDCD2)) {
    result.height_class = kSimHeightClass_GroundEffect;
    result.traits = kSimObjectTrait_RecordOriginAnchor |
        kSimObjectTrait_NoShadow;
    /* Overhead for the cloud itself, never for $DA22. That composition is the
     * ROM's own shadow ellipse, drawn 40-72px below the shared anchor: it lies
     * ON the ground and anything standing there should occlude it, which is
     * the exact opposite of what the cloud above it needs. */
    if (composition != kSimComposition_MiracleCloudShadow)
      result.traits |= kSimObjectTrait_Overhead;
    return result;
  }
  if (IsNapperPluckComposition(composition)) {
    result.height_class = kSimHeightClass_SemiGrounded;
    result.virtual_height = kSimVirtualHeight_SemiGrounded;
    return result;
  }
  if (CompositionIn(composition, 0xE99C, 0xE9C6)) {
    result.height_class = kSimHeightClass_WaterPlane;
    result.traits = kSimObjectTrait_WaterPlane | kSimObjectTrait_NoShadow;
    return result;
  }

  /* A classified strike state overrides the record's flight plane, so the
   * body and its own ground-anchored bolt cannot separate. The bolt frames
   * themselves were already claimed by the ground-effect branch above. */
  if (type == kSimRecordClass_BlueDragon &&
      semantic_state == kSimRecordState_BlueDragonStrike) {
    result.height_class = kSimHeightClass_GroundStrike;
    return result;
  }

  /* Record semantics supply the default plane. The angel is identified by its
   * record and class only: the $A627-$A792 pose frames are also borrowed by
   * miracle effect records (observed on a type-$04 record during the kind-5
   * miracle), and those must not inherit the angel's flight plane. */
  bool flying_actor = record_address == kActRaiserWram_SimAngelRecord ||
      type == kSimRecordClass_Angel ||
      (type >= kSimRecordClass_EnemyFirst &&
       type <= kSimRecordClass_EnemyLast);
  if (flying_actor) {
    result.height_class = kSimHeightClass_Flying;
    result.virtual_height = kSimVirtualHeight_Flying;
    /* This class is physically above the town, so terrain may never occlude
     * it. Classified contact states returned earlier remain in the terrain
     * depth sort while they are on or striking the ground. */
    result.traits |= kSimObjectTrait_Overhead;
    return result;
  }
  result.height_class = kSimHeightClass_Grounded;
  return result;
}

bool Sim3D_HeightClassIsOccludable(SimHeightClass height_class) {
  switch (height_class) {
    case kSimHeightClass_Grounded:
    case kSimHeightClass_WaterPlane:
      return true;
    case kSimHeightClass_GroundEffect:
    case kSimHeightClass_SemiGrounded:
    case kSimHeightClass_GroundStrike:
    case kSimHeightClass_None:
    case kSimHeightClass_Flying:
    case kSimHeightClass_FlyingProjectile:
    case kSimHeightClass_MapPlane:
    case kSimHeightClass_Count:
      break;
  }
  return false;
}

const char *Sim3D_HeightClassName(SimHeightClass height_class) {
  switch (height_class) {
    case kSimHeightClass_None: return "none";
    case kSimHeightClass_Grounded: return "grounded";
    case kSimHeightClass_WaterPlane: return "water_plane";
    case kSimHeightClass_GroundEffect: return "ground_effect";
    case kSimHeightClass_SemiGrounded: return "semi_grounded";
    case kSimHeightClass_Flying: return "flying";
    case kSimHeightClass_FlyingProjectile: return "flying_projectile";
    case kSimHeightClass_MapPlane: return "map_plane";
    case kSimHeightClass_GroundStrike: return "ground_strike";
    case kSimHeightClass_Count: break;
  }
  return "invalid";
}

bool Sim3D_HeightClassIsContactExact(SimHeightClass height_class) {
  return height_class == kSimHeightClass_GroundEffect ||
      height_class == kSimHeightClass_GroundStrike;
}

static uint16_t ReadMirror16(const uint8 *wram, uint32_t address) {
  return (uint16_t)(wram[address] | (wram[address + 1] << 8));
}

static int RecordIndex(uint16_t record_address, bool world_record) {
  uint16_t base = world_record ? kActRaiserWram_SimWorldRecords
                               : kActRaiserWram_SimFixedRecords;
  uint16_t stride = world_record ? kActRaiserSimWorldRecordStride
                                 : kActRaiserSimFixedRecordStride;
  uint16_t count = world_record ? kActRaiserSimWorldRecordCount
                                : kActRaiserSimFixedRecordCount;
  if (record_address < base ||
      (uint16_t)(record_address - base) % stride != 0)
    return -1;
  int index = (record_address - base) / stride;
  return index < count ? index : -1;
}

static int EffectLifetimeIndex(const SimSourceRecord *source) {
  if (!source) return -1;
  bool world = source->tier == kSimRecordTier_World;
  int local = RecordIndex(source->record_address, world);
  if (local < 0) return -1;
  return world ? kActRaiserSimFixedRecordCount + local : local;
}

static void BeginBuild(void) {
  uint32_t next_serial = s_sim_metadata.build_serial + 1;
  memset(&s_sim_metadata, 0, sizeof(s_sim_metadata));
  s_sim_metadata.active = true;
  s_sim_metadata.build_serial = next_serial;
}

void SimRenderMetadata_Reset(void) {
  memset(&s_sim_metadata, 0, sizeof(s_sim_metadata));
  SimWorldNavigationTowns_ResetCache();
  SimRenderMetadata_ResetHeightSlew();
  ResetEffectLifetimes();
}

bool SimRenderMetadata_BeginRecord(
    uint16_t record_address, bool world_record, bool alternate_attributes,
    uint16_t composition, uint16_t world_x, uint16_t world_y,
    uint16_t type, uint16_t semantic_state, uint16_t status,
    uint16_t oam_cursor_before) {
#if AR_STOCK_US
  /* The stock presenter consumes native OAM. Leave the metadata build idle. */
  return false;
#endif
  /* $01:ACD9 starts at cursor zero and visits each tier in ascending address
   * order.  <= (not merely <) also recognizes a one-record pass repeated on
   * the next emulated tick.  A clipped record followed by a later record at
   * the same zero cursor does not reset because its address increased. */
  bool began_build = !s_sim_metadata.active ||
      (oam_cursor_before == 0 &&
       record_address <= s_sim_metadata.last_record_address);
  if (began_build)
    BeginBuild();

  if (s_sim_metadata.record_active)
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_CursorMismatch;
  if ((oam_cursor_before & 3) ||
      oam_cursor_before > kActRaiserOamLowTableBytes)
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_CursorMismatch;
  if (s_sim_metadata.source_count &&
      record_address <= s_sim_metadata.last_record_address)
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_RecordOrder;
  if (oam_cursor_before != s_sim_metadata.last_oam_cursor)
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_CursorMismatch;
  if (RecordIndex(record_address, world_record) < 0)
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_InvalidRecord;
  if (!world_record && s_sim_metadata.world_started)
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_RecordOrder |
                                      kSimMetadataIntegrity_WorldSuffix;

  if (s_sim_metadata.source_count >= kSimMaxSourceRecords) {
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_Overflow;
    s_sim_metadata.record_active = false;
    return began_build;
  }

  uint8_t source_index = s_sim_metadata.source_count++;
  SimSourceRecord *source = &s_sim_metadata.sources[source_index];
  *source = (SimSourceRecord){
    .record_address = record_address,
    .composition = composition,
    .world_x = world_x,
    .world_y = world_y,
    .type = type,
    .semantic_state = world_record ? semantic_state : 0,
    .status = status,
    .oam_first = (uint16_t)(oam_cursor_before / 4),
    .fragment_first = s_sim_metadata.object_count,
    .tier = world_record ? kSimRecordTier_World : kSimRecordTier_Fixed,
    .alternate_attributes = alternate_attributes ? 1 : 0,
  };
  s_sim_metadata.current_source = source_index;
  s_sim_metadata.record_active = true;
  return began_build;
}

void SimRenderMetadata_RecordAnchor(int16_t base_x, int16_t base_y) {
  if (!s_sim_metadata.record_active) return;
  SimSourceRecord *source =
      &s_sim_metadata.sources[s_sim_metadata.current_source];
  source->anchor_x = base_x;
  source->anchor_y = base_y;
  source->anchor_valid = 1;
}

void SimRenderMetadata_RecordWord06(uint16_t value) {
  if (!s_sim_metadata.record_active) return;
  s_sim_metadata.sources[s_sim_metadata.current_source].record_word06 = value;
}


void SimRenderMetadata_RecordFlightPlan(SimEruptionFlightPlan plan) {
  if (!s_sim_metadata.record_active) return;
  s_sim_metadata.sources[s_sim_metadata.current_source].flight = plan;
}

void SimRenderMetadata_RecordClippedPart(uint8_t reason) {
  if (!s_sim_metadata.record_active) return;
  SimSourceRecord *source =
      &s_sim_metadata.sources[s_sim_metadata.current_source];
  source->clip_reason |= reason;
  if (source->clipped_parts < 0xFFFF) source->clipped_parts++;
}

static SimRenderObject *RecordObjectForPart(uint16_t slot,
                                            uint16_t attributes,
                                            bool oam_backed) {
  SimSourceRecord *source =
      &s_sim_metadata.sources[s_sim_metadata.current_source];
  uint8_t priority = (uint8_t)((attributes >> 12) & 3);
  uint8_t color_math_eligible = (attributes & 0x0800) != 0;
  SimRenderObject *prior = s_sim_metadata.object_count
      ? &s_sim_metadata.objects[s_sim_metadata.object_count - 1] : NULL;
  if (prior && prior->source_index == s_sim_metadata.current_source &&
      prior->priority == priority &&
      prior->color_math_eligible == color_math_eligible &&
      (!oam_backed || prior->oam_first + prior->oam_count == slot))
    return prior;

  if (s_sim_metadata.object_count >= kSimMaxRenderObjects) {
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_Overflow;
    return NULL;
  }
  SimObjectClassification classification = Sim3D_ClassifyObject(
      source->tier, source->type, source->semantic_state,
      source->record_address, source->composition);
  SimRenderObject *object =
      &s_sim_metadata.objects[s_sim_metadata.object_count++];
  *object = (SimRenderObject){
    .record_address = source->record_address,
    .composition = source->composition,
    .world_x = source->world_x,
    .world_y = source->world_y,
    .type = source->type,
    .semantic_state = source->semantic_state,
    .oam_first = slot,
    .part_first = s_sim_metadata.part_count,
    .priority = priority,
    .source_index = s_sim_metadata.current_source,
    .tier = source->tier,
    .color_math_eligible = color_math_eligible,
    .traits = classification.traits,
    .height_class = classification.height_class,
    .virtual_height = classification.virtual_height,
    .classified_height = classification.virtual_height,
    .foot_x = (int16_t)source->world_x,
    .foot_y = (int16_t)source->world_y,
    /* Atlas and local bounds are deliberately invalid until the shared PPU
     * rasterizer lands; zero must never be interpreted as a packed rect. */
    .atlas_valid = 0,
  };
  return object;
}

static bool AppendExactPart(SimRenderObject *object,
                            const SrPpuObjPart *part, bool synthetic) {
  if (!object || !part || !part->size ||
      object->part_first + object->part_count != s_sim_metadata.part_count) {
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_PartContract;
    return false;
  }
  if (s_sim_metadata.part_count >= kSimMaxResolvedParts) {
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_Overflow;
    if (synthetic && s_sim_metadata.synthetic_part_overflow_count < UINT16_MAX)
      s_sim_metadata.synthetic_part_overflow_count++;
    return false;
  }
  s_sim_metadata.parts[s_sim_metadata.part_count++] = *part;
  object->part_count++;
  if (synthetic) object->synthetic_part_count++;
  return true;
}

void SimRenderMetadata_RecordPart(uint16_t oam_cursor,
                                  uint16_t attributes) {
  if (!s_sim_metadata.record_active) {
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_CursorMismatch;
    return;
  }
  if ((oam_cursor & 3) || oam_cursor >= kActRaiserOamLowTableBytes) {
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_CursorMismatch;
    return;
  }

  uint16_t slot = (uint16_t)(oam_cursor / 4);
  SimSourceRecord *source =
      &s_sim_metadata.sources[s_sim_metadata.current_source];
  uint8_t obj_palette = (uint8_t)((attributes >> 9) & 7);
  if (s_sim_metadata.claimed_oam[slot])
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_Overlap;
  else {
    s_sim_metadata.claimed_oam[slot] = 1;
    s_sim_metadata.claimed_oam_count++;
  }
  s_sim_metadata.emitted_oam_count++;
  source->oam_count++;
  source->obj_palette_mask |= (uint8_t)(1u << obj_palette);

  if (source->tier == kSimRecordTier_World) {
    if (!s_sim_metadata.world_started) {
      s_sim_metadata.world_started = true;
      s_sim_metadata.world_oam_first = (uint8_t)slot;
    }
    s_sim_metadata.world_emitted_count++;
  } else if (s_sim_metadata.world_started) {
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_WorldSuffix;
  }

  SimRenderObject *object = RecordObjectForPart(slot, attributes, true);
  if (object) object->oam_count++;
}

void SimRenderMetadata_RecordExactOamPart(const SrPpuObjPart *part) {
  if (!s_sim_metadata.record_active || !s_sim_metadata.object_count || !part) {
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_PartContract;
    return;
  }
  SimRenderObject *object =
      &s_sim_metadata.objects[s_sim_metadata.object_count - 1];
  if (object->source_index != s_sim_metadata.current_source ||
      object->priority != (uint8_t)((part->tile_attr >> 12) & 3) ||
      object->color_math_eligible != ((part->tile_attr & 0x0800) != 0)) {
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_PartContract;
    return;
  }
  AppendExactPart(object, part, false);
}

void SimRenderMetadata_RecordSyntheticPart(uint16_t oam_cursor,
                                           const SrPpuObjPart *part) {
  if (!s_sim_metadata.record_active || !part || !part->size ||
      (oam_cursor & 3) || oam_cursor > kActRaiserOamLowTableBytes) {
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_PartContract;
    return;
  }
  if (s_sim_metadata.part_count >= kSimMaxResolvedParts) {
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_Overflow;
    if (s_sim_metadata.synthetic_part_overflow_count < UINT16_MAX)
      s_sim_metadata.synthetic_part_overflow_count++;
    return;
  }
  SimSourceRecord *source =
      &s_sim_metadata.sources[s_sim_metadata.current_source];
  SimRenderObject *object = RecordObjectForPart(
      (uint16_t)(oam_cursor / 4), part->tile_attr, false);
  if (!object) return;
  if (!AppendExactPart(object, part, true)) return;
  uint8_t obj_palette = (uint8_t)((part->tile_attr >> 9) & 7);
  source->obj_palette_mask |= (uint8_t)(1u << obj_palette);
  if (source->synthetic_parts < UINT16_MAX) source->synthetic_parts++;
  if (s_sim_metadata.synthetic_part_count < UINT16_MAX)
    s_sim_metadata.synthetic_part_count++;
}

void SimRenderMetadata_EndRecord(uint16_t oam_cursor_after) {
  if (!s_sim_metadata.record_active) {
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_CursorMismatch;
    return;
  }
  SimSourceRecord *source =
      &s_sim_metadata.sources[s_sim_metadata.current_source];
  uint16_t expected =
      (uint16_t)((source->oam_first + source->oam_count) * 4);
  if ((oam_cursor_after & 3) ||
      oam_cursor_after > kActRaiserOamLowTableBytes ||
      oam_cursor_after != expected)
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_CursorMismatch;

  source->fragment_count =
      (uint16_t)(s_sim_metadata.object_count - source->fragment_first);
  if (!source->oam_count) s_sim_metadata.zero_oam_source_count++;
  s_sim_metadata.last_record_address = source->record_address;
  s_sim_metadata.last_oam_cursor = oam_cursor_after;
  s_sim_metadata.record_active = false;
}

bool SimRenderMetadata_CopyAtlasInput(SimAtlasBuildInput *out) {
  if (!out || !s_sim_metadata.active || s_sim_metadata.record_active)
    return false;
  memset(out, 0, sizeof(*out));
  out->build_serial = s_sim_metadata.build_serial;
  out->object_count = s_sim_metadata.object_count;
  out->part_count = s_sim_metadata.part_count;
  memcpy(out->objects, s_sim_metadata.objects,
         sizeof(SimRenderObject) * out->object_count);
  memcpy(out->parts, s_sim_metadata.parts,
         sizeof(SrPpuObjPart) * out->part_count);
  return true;
}

bool SimRenderMetadata_AtlasReady(void) {
  return s_sim_metadata.active && !s_sim_metadata.record_active &&
      s_sim_metadata.atlas_valid && !s_sim_metadata.integrity_flags;
}

bool SimRenderMetadata_CommitAtlas(
    uint32_t build_serial, const SimRenderObject *objects,
    uint16_t object_count, bool atlas_valid,
    uint16_t atlas_width, uint16_t atlas_height,
    uint16_t atlas_used_width, uint16_t atlas_used_height,
    uint32_t integrity_flags) {
  if (!s_sim_metadata.active || s_sim_metadata.record_active ||
      build_serial != s_sim_metadata.build_serial ||
      object_count != s_sim_metadata.object_count ||
      (object_count && !objects))
    return false;

  const uint32_t atlas_failures =
      kSimMetadataIntegrity_AtlasOverflow |
      kSimMetadataIntegrity_AtlasRasterFailure;
  s_sim_metadata.integrity_flags |= integrity_flags & atlas_failures;
  /* SimRenderAtlas_Build owns packing, descriptor bounds and overlap. Commit
   * only closes the matching build transaction and publishes its result; a
   * second O(n^2) verification here used to re-prove the builder's output. */
  bool dimensions_valid = atlas_valid && atlas_width && atlas_height &&
      atlas_used_width <= atlas_width && atlas_used_height <= atlas_height;
  if (!dimensions_valid &&
      !(s_sim_metadata.integrity_flags & atlas_failures))
    s_sim_metadata.integrity_flags |= kSimMetadataIntegrity_AtlasRasterFailure;

  s_sim_metadata.atlas_valid = dimensions_valid &&
      !(s_sim_metadata.integrity_flags & atlas_failures);
  s_sim_metadata.atlas_width = s_sim_metadata.atlas_valid ? atlas_width : 0;
  s_sim_metadata.atlas_height = s_sim_metadata.atlas_valid ? atlas_height : 0;
  s_sim_metadata.atlas_used_width =
      s_sim_metadata.atlas_valid ? atlas_used_width : 0;
  s_sim_metadata.atlas_used_height =
      s_sim_metadata.atlas_valid ? atlas_used_height : 0;

  for (uint16_t i = 0; i < object_count; i++) {
    SimRenderObject *dst = &s_sim_metadata.objects[i];
    if (s_sim_metadata.atlas_valid) {
      dst->foot_x = objects[i].foot_x;
      dst->foot_y = objects[i].foot_y;
      dst->local_x0 = objects[i].local_x0;
      dst->local_y0 = objects[i].local_y0;
      dst->local_x1 = objects[i].local_x1;
      dst->local_y1 = objects[i].local_y1;
      dst->atlas_x = objects[i].atlas_x;
      dst->atlas_y = objects[i].atlas_y;
      dst->atlas_w = objects[i].atlas_w;
      dst->atlas_h = objects[i].atlas_h;
      dst->atlas_valid = objects[i].atlas_valid;
    } else {
      dst->local_x0 = dst->local_y0 = 0;
      dst->local_x1 = dst->local_y1 = 0;
      dst->atlas_x = dst->atlas_y = 0;
      dst->atlas_w = dst->atlas_h = 0;
      dst->atlas_valid = 0;
    }
  }
  return true;
}

/* Per-world-record presentation-height animation. This is host-only easing
 * state on the game thread: it is folded into the immutable per-frame value
 * copy, so the presentation path still reads one self-contained snapshot. */
typedef struct SimHeightSlew {
  int16_t height;
  uint32_t last_serial;
  bool active;
} SimHeightSlew;

static SimHeightSlew s_height_slew[kActRaiserSimWorldRecordCount];
static bool s_height_slew_used;

void SimRenderMetadata_ResetHeightSlew(void) {
  if (!s_height_slew_used) return;
  memset(s_height_slew, 0, sizeof(s_height_slew));
  s_height_slew_used = false;
}

/* Read the arc the effect pass already advanced this build and apply it to
 * the record's billboards. Gated on the exact composition rather than on the
 * height class, because the angel arrow shares
 * kSimHeightClass_FlyingProjectile and must keep its fixed altitude. Runs
 * before the slew, so the ramp smooths the arc rather than competing with it.
 *
 * The authentic strategy is the absence of this application -- every fireball
 * keeps the constant plane its classification gives it and the ROM's own map
 * path -- but NOT the absence of the arc itself. The model is advanced for
 * every classified fireball on every build in town, drawn or not, because a
 * flight is continuous whether or not anyone is looking at it. Switching the
 * enhanced town off mid-eruption and back on again therefore resumes each
 * fireball exactly where its arc had got to, instead of re-anchoring it at
 * the crater half way to the ground. */
/* AR_ERUPTDBG=1: the airborne/burning split, printed whenever it changes.
 *
 * This is what answers "why did that arc not start a fire?". A fireball and
 * the fire it leaves are THE SAME RECORD -- the landing command hands the
 * record over to the ground-fire script, and the next throw takes it back --
 * so `air + fire` is capped at the eruption's eight record slots and an
 * instant with eight fireballs in the air has, by construction, nothing
 * burning. Measured over the captured eruption: air=7/fire=1 most often,
 * air=8/fire=0 next, and the sum never above eight. */
static void EruptionCensus(const SimFrameData *dst) {
  static int dbg = -1;
  static int last = -1;
  if (dbg < 0) dbg = getenv("AR_ERUPTDBG") ? 1 : 0;
  if (!dbg) return;
  int air = 0, fire = 0;
  for (uint16_t i = 0; i < dst->effect_count; i++) {
    if (dst->effects[i].kind == kSimEffect_VolcanoFireball) air++;
    if (dst->effects[i].kind == kSimEffect_VolcanoGroundFire) fire++;
  }
  int state = air * 16 + fire;
  if ((air || fire) && state != last) {
    last = state;
    RuntimeLog_Printf("[erupt] census air=%d fire=%d\n", air, fire);
  }
}


static void ApplyProjectileArc(SimFrameData *dst) {
  if (EruptionPresentationDisabled()) return;

  /* AR_ERUPTDBG=1: one summary line whenever the answer changes. This is the
   * question that cannot be settled by looking at the screen -- "the pass is
   * not running" and "the pass is running and I dislike it" produce very
   * different fixes, and only this tells them apart. */
  { static int dbg = -1;
    static int last = -2;
    if (dbg < 0) dbg = getenv("AR_ERUPTDBG") ? 1 : 0;
    if (dbg) {
      int state = SimFrameIsProjected(dst) ? 1 : 0;
      if (state != last) {
        last = state;
        RuntimeLog_Printf("[erupt] arc pass %s (master_enabled=%d view=%d objects=%u)\n",
                state ? "ACTIVE" : "INACTIVE -- fireballs stay on the ROM path",
                (int)dst->master_enabled, (int)dst->view,
                (unsigned)dst->object_count);
      }
    } }
  EruptionCensus(dst);
  if (EruptionPathForFrame(dst) == kSimEruptionPath_Authentic) return;
  for (uint16_t i = 0; i < dst->object_count; i++) {
    SimRenderObject *object = &dst->objects[i];
    if (object->tier != kSimRecordTier_World ||
        !IsVolcanoFireballComposition(object->composition))
      continue;
    int index = RecordIndex(object->record_address, true);
    if (index < 0) continue;
    const SimProjectileArc *arc = &s_projectile_arc[index];
    /* CaptureEffectInstances stepped this arc earlier in the same build. A
     * stale serial means it did not -- the record was not classified as a
     * fireball this build, or effect capture bailed on invalid metadata -- and
     * the honest response is to leave the billboard on its classified plane
     * rather than apply a height from a previous frame. */
    if (!arc->active || arc->last_serial != dst->build_serial) continue;
    object->virtual_height = arc->height;
    object->offset_x = arc->offset_x;
    object->offset_y = arc->offset_y;
    /* Unconditional: the ROM's own placement of this record is replaced
     * outright, so the billboard never draws where the ROM put it. The art
     * itself is not discarded -- DrawSimEffectFireballHeads redraws it at the
     * arc head. `arc->hidden` is deliberately not consulted here; it decides
     * whether the EFFECT exists at all, which is a different question. */
    object->hidden = kSimEruptionWithholdFireballBillboard;
  }
}

static void ApplyHeightSlew(SimFrameData *dst) {
  /* The easing exists only for the projected view. With the SIM 3D master
   * off, in a picker, or on a fallback frame, the table is cleared so a later
   * enable starts every actor on its classified plane instead of replaying a
   * stale ramp. */
  if (!SimFrameIsProjected(dst)) {
    SimRenderMetadata_ResetHeightSlew();
    return;
  }

  for (uint16_t i = 0; i < dst->object_count; i++) {
    SimRenderObject *object = &dst->objects[i];
    if (object->tier != kSimRecordTier_World) continue;
    int index = RecordIndex(object->record_address, true);
    if (index < 0) continue;
    SimHeightSlew *slew = &s_height_slew[index];
    s_height_slew_used = true;

    /* Every fragment of one record shares its source's classification, so the
     * record steps once per build and later fragments only read the result. */
    if (slew->active && slew->last_serial == dst->build_serial) {
      object->virtual_height = slew->height;
      continue;
    }

    /* A height that a presentation stage is already driving frame by frame is
     * a trajectory, not a plane change, and must not be eased into. The slew
     * exists to ramp an actor between the CONSTANT planes its classification
     * hands out; applied to a ballistic arc it becomes a low-pass filter on
     * the curve. Measured: with a 320-pixel apex over a forty-frame throw the
     * arc asks for 316 at the top while a four-a-frame ramp has reached 72,
     * so the sprite crawled along the ground while its own trail flew the arc
     * overhead -- the two coming from different sources was the whole
     * discrepancy. Keyed on the composition rather than on a published
     * "is travelling" flag so it survives the fireball's billboard being
     * withheld, and so un-withholding it cannot quietly reintroduce the
     * filter. */
    if (IsVolcanoFireballComposition(object->composition)) {
      slew->height = object->virtual_height;
      slew->active = true;
      slew->last_serial = dst->build_serial;
      continue;
    }
    int16_t target = object->virtual_height;
    /* Ramp only a record that was present in the immediately preceding build.
     * A recycled slot is a different actor and must not inherit the previous
     * occupant's plane. Contact-critical classes are positioned by the ROM and
     * must land exactly on their first frame. */
    bool continuous = slew->active &&
        slew->last_serial + 1 == dst->build_serial;
    if (!continuous ||
        Sim3D_HeightClassIsContactExact(
            (SimHeightClass)object->height_class)) {
      slew->height = target;
    } else if (slew->height < target) {
      slew->height = (int16_t)(slew->height + kSimHeightSlewStep < target
          ? slew->height + kSimHeightSlewStep : target);
    } else if (slew->height > target) {
      slew->height = (int16_t)(slew->height - kSimHeightSlewStep > target
          ? slew->height - kSimHeightSlewStep : target);
    }
    slew->active = true;
    slew->last_serial = dst->build_serial;
    object->virtual_height = slew->height;
  }
}


int16_t Sim3D_SourceDrawLift(const SimSourceRecord *source,
                             unsigned height_scale_x100) {
  if (!source || source->tier != kSimRecordTier_World) return 0;
  /* The same pure classifier the object pass uses, run from the source
   * record's own fields. It has to be reachable this way: a record the sprite
   * window took away entirely emitted no parts, so it has no entry in
   * objects[] to read a height from -- and that is exactly the record whose
   * cover placement matters most. */
  SimObjectClassification classification = Sim3D_ClassifyObject(
      source->tier, source->type, source->semantic_state,
      source->record_address, source->composition);
  long lift = (long)classification.virtual_height *
      (long)height_scale_x100 / kPercentScale;
  if (lift < 0) lift = 0;
  if (lift > 0x7FFF) lift = 0x7FFF;
  return (int16_t)lift;
}

bool Sim3D_ObjectCastsShadow(const SimRenderObject *object) {
  if (!object || !object->atlas_valid) return false;
  if (object->tier != kSimRecordTier_World) return false;
  if (object->traits & (kSimObjectTrait_MapPlane | kSimObjectTrait_NoShadow))
    return false;
  return object->atlas_w > 0 && object->atlas_h > 0 &&
      object->local_x1 > object->local_x0 &&
      object->local_y1 > object->local_y0;
}

SimRenderFeatureMask Sim3D_ResolveFeatureMask(
    SimRenderFeatureMask requested_features,
    SimRenderFeatureMask implemented_features,
    SimViewKind view, bool master_enabled, bool metadata_valid) {
  if (!master_enabled || view != kSimView_Enhanced)
    return 0;

  SimRenderFeatureMask features =
      requested_features & implemented_features & kSimFeature_All;
  if (!(features & kSimFeature_SeparatedComposite)) return 0;

  /* Object metadata is a sprite-only dependency. The separated composite, the
   * ground projection and the world underlay are built from captured plane
   * pixels and the camera, none of which the semantic record pass supplies,
   * so an unusable object list costs the sprites and nothing else. */
  if (!metadata_valid)
    features &= ~(kSimFeature_ObjectBillboards | kSimFeature_VirtualHeight |
                  kSimFeature_Shadows | kSimFeature_SoftShadows |
                  kSimFeature_RimLight | kSimFeature_EffectLighting |
                  kSimFeature_Particles);

  if (!(features & kSimFeature_ObjectBillboards))
    features &= ~(kSimFeature_VirtualHeight | kSimFeature_Shadows |
                  kSimFeature_SoftShadows | kSimFeature_RimLight);
  /* SoftShadows deliberately does NOT depend on shader availability: D4b's
   * blur is ordinary blended draws over the mask target, so it works on every
   * renderer backend. A missing blur target degrades to the hard silhouette at
   * draw time rather than clearing the bit here. */
  if (!(features & kSimFeature_Shadows))
    features &= ~kSimFeature_SoftShadows;
  /* The underlay is drawn in the ground plane, positioned by the same
   * view/projection transform as the town's own ground mesh. With the flat
   * view there is no plane to extend and no transform to share. */
  if (!(features & kSimFeature_GroundProjection))
    features &= ~(kSimFeature_WorldUnderlay | kSimFeature_EffectLighting |
                  kSimFeature_Particles);
  /* Both cull cues describe the same boundary on the extended ground. Without
   * the extension there is no out-of-range ground to mark, and the finite
   * town's own edge already says everything there is to say. */
  if (!(features & kSimFeature_WorldUnderlay))
    features &= ~(kSimFeature_CloudShroud | kSimFeature_CullHaze |
                  kSimFeature_GlobeUnderlay);
  /* The backdrop is a gradient anchored to the projected horizon. The flat
   * view has no horizon to anchor to, and the flat clear it would replace is
   * already correct there. */
  if (!(features & kSimFeature_GroundProjection))
    features &= ~kSimFeature_Backdrop;
  return features;
}

static void CaptureWorldNavigationState(SimFrameData *dst,
                                        const uint8 *wram) {
  dst->world_navigation_state_valid = true;
  SimWorldNavigationFrame *navigation = &dst->world_navigation;
  navigation->focus_x =
      ReadMirror16(wram, kActRaiserWram_WorldFocusX);
  navigation->focus_y =
      ReadMirror16(wram, kActRaiserWram_WorldFocusY);
  for (int i = 0; i < 4; i++) {
    navigation->matrix[i] = (int16_t)ReadMirror16(
        wram, kActRaiserWram_WorldMatrixA + i * 2);
    navigation->next_matrix[i] = (int16_t)ReadMirror16(
        wram, kActRaiserWram_WorldNextMatrixA + i * 2);
  }
  navigation->rotation =
      ReadMirror16(wram, kActRaiserWram_WorldRotation);
  navigation->zoom_current =
      ReadMirror16(wram, kActRaiserWram_WorldZoomCurrent);
  navigation->zoom_target =
      ReadMirror16(wram, kActRaiserWram_WorldZoomTarget);
  navigation->active_location = wram[kActRaiserWram_WorldLocation];
  navigation->transition_request = wram[kActRaiserWram_TransitionRequest];
}

void SimRenderMetadata_CaptureSkyPalaceFrame(
    SimFrameData *dst, const uint8 *wram, bool enabled) {
  if (!dst || !wram || !enabled ||
      wram[kActRaiserWram_MapGroup] != kActRaiserMapGroup_NonAction ||
      wram[kActRaiserWram_CurrentMap] != kActRaiserNonActionMap_SkyPalace)
    return;
  dst->master_enabled = true;
  CaptureWorldNavigationState(dst, wram);
  SimWorldNavigationTowns_CaptureCached(wram, &dst->world_navigation_towns);
  dst->underlay_serial = SimWorldMap_DevelopedAvailable() ? SimWorldMap_Serial() : 0;
  dst->view = SimWorldNavigationScene_BuildSkyPalace(
      &dst->world_navigation_scene, dst->world_navigation.focus_x,
      dst->world_navigation.focus_y, dst->world_navigation.active_location,
      dst->underlay_serial) ? kSimView_SkyPalace : kSimView_AuthenticFallback;
  dst->view_reason = dst->view == kSimView_SkyPalace
      ? kSimViewReason_Enabled : kSimViewReason_InvalidPalaceScene;
}

void SimRenderMetadata_CaptureDeathHeimCompletionFrame(
    SimFrameData *dst, const uint8 *wram, uint8_t brightness) {
  if (!dst || !wram) return;
  ActRaiserWorldRegion region;
  if (!ActRaiserWorldLocation_Region(7, &region)) return;
  const uint16_t x = region.x + 128, y = region.y + 128;
  dst->underlay_serial = SimWorldMap_DevelopedAvailable() ? SimWorldMap_Serial() : 0;
  dst->death_heim_completion_world = SimWorldNavigationScene_BuildSkyPalace(
      &dst->world_navigation_scene, x, y, 7, dst->underlay_serial);
  dst->world_navigation.focus_x = x;
  dst->world_navigation.focus_y = y;
  dst->world_navigation.active_location = 7;
  dst->world_navigation_brightness = brightness;
  SimWorldNavigationTowns_CaptureCached(wram, &dst->world_navigation_towns);
}

void SimRenderMetadata_CaptureFrame(
    SimFrameData *dst, const uint8 *wram, bool town_master_enabled,
    bool world_navigation_enabled, SimRenderFeatureMask requested_features,
    uint32_t diagnostic_layer_mask, SimRenderFeatureMask implemented_features) {
  SimRenderMetadata_CaptureFrameWithUnderlay(dst, wram, town_master_enabled,
      world_navigation_enabled, requested_features, diagnostic_layer_mask,
      implemented_features,
      SimWorldMap_DevelopedAvailable() ? SimWorldMap_Serial() : 0);
}

void SimRenderMetadata_CaptureFrameWithUnderlay(
    SimFrameData *dst, const uint8 *wram, bool town_master_enabled,
    bool world_navigation_enabled,
    SimRenderFeatureMask requested_features,
    uint32_t diagnostic_layer_mask,
    SimRenderFeatureMask implemented_features, uint32_t underlay_serial) {
  if (!dst) return;
  memset(dst, 0, sizeof(*dst));
  /* Zero is a deliberate "ground everything" tuning value, so a frame that is
   * never annotated must still default to the catalogue heights. */
  dst->height_scale_x100 = kPercentScale;
  dst->requested_features = requested_features & kSimFeature_All;
  dst->diagnostic_layer_mask = diagnostic_layer_mask;
  if (!wram) return;

  uint8_t map_group = wram[kActRaiserWram_MapGroup];
  uint8_t map_number = wram[kActRaiserWram_CurrentMap];
  bool town = ActRaiser_IsSimulationTown(map_group, map_number);
  bool world_navigation =
      map_group == kActRaiserMapGroup_NonAction &&
      map_number == kActRaiserNonActionMap_WorldMap;
  dst->master_enabled = town ? town_master_enabled
      : world_navigation ? world_navigation_enabled : false;
  dst->town = town ? map_number : 0;
  int underlay_x = 0, underlay_y = 0;
  if (town && underlay_serial &&
      SimWorldMap_OriginForTown(map_number, &underlay_x, &underlay_y)) {
    dst->underlay_serial = underlay_serial;
    dst->underlay_origin_tile_x = (uint8_t)underlay_x;
    dst->underlay_origin_tile_y = (uint8_t)underlay_y;
  } else if (world_navigation && underlay_serial) {
    /* The navigation scene consumes the complete map, so its origin is zero. */
    dst->underlay_serial = underlay_serial;
  }
  dst->game_frame = ReadMirror16(wram, kActRaiserWram_GameFrame);
  dst->camera_x = ReadMirror16(wram, kActRaiserWram_Bg1CameraX);
  dst->camera_y = ReadMirror16(wram, kActRaiserWram_Bg1CameraY);
  dst->picker_flag =
      ReadMirror16(wram, kActRaiserWram_SimMapPickerFlag);
  dst->miracle_kind =
      ReadMirror16(wram, kActRaiserWram_SimMiracleKind);
  dst->miracle_user_active =
      ReadMirror16(wram, kActRaiserWram_SimUserMiracleActive);
  dst->miracle_posted_active =
      ReadMirror16(wram, kActRaiserWram_SimPostedMiracleActive);
  dst->miracle_visual_complete =
      ReadMirror16(wram, kActRaiserWram_SimMiracleVisualComplete);
  dst->miracle_actor_done =
      ReadMirror16(wram, kActRaiserWram_SimMiracleActorDone);
  if (town && dst->miracle_kind == 3 && !dst->picker_flag &&
      !dst->miracle_actor_done &&
      (dst->miracle_user_active || dst->miracle_posted_active)) {
    const uint16_t phase = ReadMirror16(wram, kActRaiserWram_SimSunPhase);
    const uint16_t x = ReadMirror16(wram, kActRaiserWram_SimAimedMapCellX);
    const uint16_t y = ReadMirror16(wram, kActRaiserWram_SimAimedMapCellY);
    if (phase < kSimSunDuration && x < 32 && y < 32) {
      dst->sun_miracle = (SimSunMiracle){
          .active = true, .phase = phase,
          .target_x = (uint16_t)((x & ~3u) * 16),
          .target_y = (uint16_t)((y & ~3u) * 16)};
    }
  }
  if (world_navigation) {
    CaptureWorldNavigationState(dst, wram);
    SimWorldNavigationTowns_CaptureCached(wram, &dst->world_navigation_towns);
  }

  if (town) {
    for (int i = 0; i < kActRaiserSimWorldRecordCount; i++) {
      uint32_t address = kActRaiserWram_SimWorldRecords +
          i * kActRaiserSimWorldRecordStride;
      if (ReadMirror16(wram, address) != 0)
        dst->world_record_occupancy++;
    }
    dst->build_serial = s_sim_metadata.build_serial;
    dst->integrity_flags = s_sim_metadata.integrity_flags;
    dst->atlas_valid = s_sim_metadata.atlas_valid;
    dst->atlas_width = s_sim_metadata.atlas_width;
    dst->atlas_height = s_sim_metadata.atlas_height;
    dst->atlas_used_width = s_sim_metadata.atlas_used_width;
    dst->atlas_used_height = s_sim_metadata.atlas_used_height;
    if (s_sim_metadata.record_active)
      dst->integrity_flags |= kSimMetadataIntegrity_CursorMismatch;
    dst->metadata_valid = s_sim_metadata.active && !dst->integrity_flags;
    dst->view_reason = dst->master_enabled
        ? kSimViewReason_Enabled : kSimViewReason_Disabled;
#if AR_SIM3D_PICKER_TOPDOWN
    /* An active position picker owns the frame: the authentic flat view is
     * pixel- and input-identical to the original game by construction. */
    if (dst->picker_flag) {
      dst->view = kSimView_AuthenticPicker;
      dst->view_reason = kSimViewReason_Picker;
    } else
#endif
      /* Broken object metadata deliberately does NOT drop the view. The
       * ground, projection and camera have separate capture gates; only the
       * sprites depend on this metadata. */
      dst->view = kSimView_Enhanced;
  } else if (!world_navigation || !world_navigation_enabled) {
    dst->view = kSimView_None;
    dst->view_reason = world_navigation
        ? kSimViewReason_Disabled : kSimViewReason_OutsideScene;
  } else if (!underlay_serial) {
    dst->view = kSimView_AuthenticFallback;
    dst->view_reason = kSimViewReason_WorldMapUnavailable;
  } else if (!SimWorldNavigationScene_Build(
                 &dst->world_navigation_scene, &dst->world_navigation,
                 dst->underlay_serial)) {
    /* A singular camera transform cannot produce a complete host plane.
     * Never expose a half-configured scene; keep the authentic renderer for
     * this frame and let a later valid matrix recover automatically. */
    dst->view = kSimView_AuthenticFallback;
    dst->view_reason = kSimViewReason_InvalidWorldTransform;
  } else {
    dst->view = kSimView_WorldNavigation;
    dst->view_reason = kSimViewReason_Enabled;
  }

  /* Leaving town retires every live emitter, but generation stays monotonic so
   * an old queued FrameSlot can never alias a newly allocated record on re-entry. */
  if (!town) ClearEffectLifetimes();
  /* The arcs and the learned crater are scoped to one town's eruption. Retire
   * them on the way out AND on a direct town change, so a later eruption
   * cannot inherit a crater from a different map or resume a record slot's
   * flight as though no time had passed. */
  if (dst->town != s_arc_town) ResetProjectileArcs();
  s_arc_town = dst->town;
  if (town) CaptureEruptionCraterAnchor(dst->town);

  /* The semantic record producer describes simulation-town records only.
   * Never leak its last town build into a $09 frame: navigation OAM has a
   * separate Palace/UI contract and will be captured explicitly in Step 4. */
  if (town) {
    dst->emitted_oam_count = s_sim_metadata.emitted_oam_count;
    dst->claimed_oam_count = s_sim_metadata.claimed_oam_count;
    dst->synthetic_part_count = s_sim_metadata.synthetic_part_count;
    dst->synthetic_part_overflow_count =
        s_sim_metadata.synthetic_part_overflow_count;
    dst->source_count = s_sim_metadata.source_count;
    dst->zero_oam_source_count = s_sim_metadata.zero_oam_source_count;
    dst->object_count = s_sim_metadata.object_count;
    if (s_sim_metadata.world_started) {
      uint16_t world_end = s_sim_metadata.last_oam_cursor / 4;
      dst->world_oam_first = s_sim_metadata.world_oam_first;
      if (world_end >= dst->world_oam_first)
        dst->world_oam_count =
            (uint8_t)(world_end - dst->world_oam_first);
      if (dst->world_oam_count != s_sim_metadata.world_emitted_count) {
        dst->integrity_flags |= kSimMetadataIntegrity_WorldSuffix;
        dst->metadata_valid = false;
      }
    }
    memcpy(dst->sources, s_sim_metadata.sources,
           sizeof(SimSourceRecord) * dst->source_count);
    memcpy(dst->objects, s_sim_metadata.objects,
           sizeof(SimRenderObject) * dst->object_count);
    CaptureEffectInstances(dst);
  }
  ApplyProjectileArc(dst);
  ApplyHeightSlew(dst);

  dst->effective_features = Sim3D_ResolveFeatureMask(
      dst->requested_features, implemented_features, dst->view,
      dst->master_enabled, dst->metadata_valid);
  /* Capture owned semantic neighbours only for an eligible SIM frame. No
   * environment/settings reads, borrowed WRAM, or extra work on the off path. */
  if (dst->underlay_serial &&
      (dst->effective_features & kSimFeature_GlobeUnderlay))
    SimWorldNavigationTowns_CaptureCached(wram, &dst->world_navigation_towns);
  if (!dst->effect_metadata_valid)
    dst->effective_features &= ~(kSimFeature_EffectLighting |
                                 kSimFeature_Particles);
}

SimPresentationDecision Sim3D_PresentationDecision(const SimFrameData *frame) {
  if (!frame) return (SimPresentationDecision){kSimView_None, "no_frame"};
  if (frame->view == kSimView_Enhanced && !frame->separated_valid) {
    return (SimPresentationDecision){kSimView_AuthenticFallback,
        frame->master_enabled ? Sim3D_CaptureStatusName(
            (Sim3DCaptureStatus)frame->separated_status) : "disabled"};
  }
  const char *reason = "outside_scene";
  switch (frame->view_reason) {
    case kSimViewReason_OutsideScene: break;
    case kSimViewReason_Enabled: reason = "enabled"; break;
    case kSimViewReason_Disabled: reason = "disabled"; break;
    case kSimViewReason_Picker: reason = "position_picker"; break;
    case kSimViewReason_WorldMapUnavailable: reason = "world_map_unavailable"; break;
    case kSimViewReason_InvalidWorldTransform: reason = "invalid_world_transform"; break;
    case kSimViewReason_InvalidPalaceScene: reason = "invalid_palace_scene"; break;
  }
  return (SimPresentationDecision){frame->view, reason};
}

const char *Sim3D_ViewName(SimViewKind view) {
  switch (view) {
    case kSimView_None: return "none";
    case kSimView_Enhanced: return "enhanced";
    case kSimView_WorldNavigation: return "world_navigation";
    case kSimView_SkyPalace: return "sky_palace";
    case kSimView_AuthenticPicker: return "authentic_picker";
    case kSimView_AuthenticFallback: return "authentic_fallback";
  }
  return "unknown";
}

const char *Sim3D_CaptureStatusName(Sim3DCaptureStatus status) {
  switch (status) {
    case kSim3DCapture_Inactive: return "inactive";
    case kSim3DCapture_MasterOff: return "master_off";
    case kSim3DCapture_NotRequested: return "not_requested";
    case kSim3DCapture_Picker: return "picker";
    case kSim3DCapture_NoRenderer: return "no_renderer";
    case kSim3DCapture_OverlayConflict: return "overlay_conflict";
    case kSim3DCapture_UnsupportedPpu: return "unsupported_ppu";
    case kSim3DCapture_UnsupportedColorMath:
      return "unsupported_color_math";
    case kSim3DCapture_AllocationFailure: return "allocation_failure";
    case kSim3DCapture_Capturing: return "capturing";
    case kSim3DCapture_AtlasInvalid: return "atlas_invalid";
    case kSim3DCapture_PixelMismatch: return "pixel_mismatch";
    case kSim3DCapture_Ready: return "ready";
  }
  return "unknown";
}
