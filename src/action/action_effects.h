#ifndef AR_ACTION_EFFECTS_H
#define AR_ACTION_EFFECTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "action_ray_field.h"
#include "action_water_field.h"
#include "action_moon_field.h"
#include "action_marsh_field.h"
#include "action_castle_field.h"
#include "action_glow_field.h"
#include "action_arc_field.h"
#include "action_projectile_field.h"
#include "action_surface_field.h"
#include "action_actor_effects.h"
#include "action_woodland_state.h"
#include "action_atmosphere_field.h"
#include "diorama/diorama_trunk_settings.h"

/* Presentation-only action-stage effects. The game-thread capture owns every
 * WRAM read and publishes this small value-copy through FrameSlot; present.c
 * must never infer spell identity from live game state. */
/* Values match the ROM's spell IDs at controller +$38 ($00:9F13 dispatches
 * 1/2/3/4 to $9F25/$9F71/$9FBB/$9FFA), so the captured kind IS the game's own
 * identity rather than a presentation-side renumbering. */
typedef enum ActionEffectKind {
  kActionEffect_None = 0,
  kActionEffect_MagicalFire = 1,
  kActionEffect_MagicalStardust = 2,
  kActionEffect_MagicalAura = 3,
  kActionEffect_MagicalLight = 4,
  /* Presentation-only scene accents. These values deliberately follow the
   * ROM spell IDs so the established spell identities remain stable. */
  kActionEffect_WallTorch,
  kActionEffect_EnemyFireball,
  kActionEffect_LightningTrap,
  kActionEffect_BloodpoolBossLightning,
  kActionEffect_SwordBeam,
  kActionEffect_MarahnaFireball,
  kActionEffect_MarahnaLightningLink,
  kActionEffect_MarahnaBossLightning,
  kActionEffect_AitosLavaPit,
  kActionEffect_AitosLavaFireball,
  kActionEffect_AitosStatueFire,
  kActionEffect_AitosMoltenRock,
  kActionEffect_AitosWaterSplash,
  kActionEffect_AitosWaterfall,
  kActionEffect_AitosWaterfallMist,
  /* Act 2's broad, side-on lava lakes use a different source plane and
   * lighting profile from Act 1's isometric pit mouths. */
  kActionEffect_AitosLavaReservoir,
  kActionEffect_MinotaurAxe,
  kActionEffect_FlamingWheel,
  kActionEffect_FlamingWheelProjectile,
  kActionEffect_IceDragonIceBall,
  kActionEffect_TanzaraProjectile,
  kActionEffect_CentaurLightning,
  kActionEffect_NorthwallBossMagic,
  kActionEffect_ForestCanopyLight,
  kActionEffect_ForestLeaves,
  kActionEffect_ForestForwardLight,
  kActionEffect_CaveWater,
  kActionEffect_CaveDrips,
  kActionEffect_TempleDust,
  kActionEffect_TowerWindowLight,
  kActionEffect_LandingDust,
  kActionEffect_CaveMist,
  kActionEffect_CaveSheen,
  kActionEffect_CaveAmbientLight,
  kActionEffect_TempleGrit,
  kActionEffect_TempleGroundMist,
  kActionEffect_FillmoreStatueOrb,
  kActionEffect_BloodpoolWater,
  kActionEffect_BloodpoolMist,
  kActionEffect_BloodpoolMoonlight,
  kActionEffect_BloodpoolMoonReflection,
  kActionEffect_BloodpoolTimber,
  kActionEffect_BloodpoolAir,
  kActionEffect_BloodpoolCloud,
  kActionEffect_CastleLight,
  kActionEffect_CastleSky,
  kActionEffect_CastleMist,
  kActionEffect_CastleWater,
  kActionEffect_AuthoredLight,
  kActionEffect_AuthoredMotes,
  kActionEffect_AuthoredMist,
  kActionEffect_AuthoredFloorMist,
  kActionEffect_AuthoredParticleArea,
  kActionEffect_AuthoredFan,
  kActionEffect_AuthoredWater,
  kActionEffect_AuthoredDrips,
  kActionEffect_AuthoredSpray,
  kActionEffect_AuthoredCloud,
  kActionEffect_AuthoredExposure,
  kActionEffect_AuthoredContour,
  kActionEffect_AuthoredHalo,
  kActionEffect_AuthoredGradient,
  kActionEffect_AuthoredFlame,
  kActionEffect_AuthoredTorch,
  kActionEffect_AuthoredParticlePath,
  kActionEffect_AuthoredHeat,
  kActionEffect_AuthoredFoliage,
  kActionEffect_AuthoredCanopy,
  kActionEffect_AuthoredFireflies,
  kActionEffect_AuthoredStorm,
  kActionEffect_AuthoredCloudLight,
  kActionEffect_AuthoredAurora,
  kActionEffect_AuthoredStarfield,
  kActionEffect_KindCount,
} ActionEffectKind;

/* One entry per authored visual stage a style may want to distinguish. These
 * are presentation phases, not ROM animation states: several map from a state
 * number, others from a visual range where the state is shared (see
 * docs/rendering-engine.md section 9a). */
typedef enum ActionEffectPhase {
  kActionEffectPhase_None = 0,
  kActionEffectPhase_FireIgnition,
  kActionEffectPhase_FireBloom,
  /* Stardust relaunches four times per actor; each relaunch restarts the
   * particle clock through pulse_key.
   *
   * PreLaunch is created at the player with zero velocity, BEFORE the launch
   * handler
   * relocates it to the viewport edge. Shares the flying star's animation
   * state and visual, so motion is the only thing that separates them. It is
   * identified (so it is not censused as unknown) but deliberately carries no
   * style, and therefore draws nothing: decorating it put a comet on the
   * player's feet, which is what "stardust spawns in the ground" actually
   * was. */
  kActionEffectPhase_StardustPreLaunch,
  kActionEffectPhase_StardustLaunch,
  kActionEffectPhase_StardustBurst,
  kActionEffectPhase_AuraOrb,
  kActionEffectPhase_LightFlare,
  /* The column's pre-beam stage. Held deliberately dim: the investigation
   * calls out that the 24-tick pre-beam visual must not get full intensity. */
  kActionEffectPhase_LightBeamCharge,
  kActionEffectPhase_LightBeam,
  kActionEffectPhase_WallTorch,
  kActionEffectPhase_EnemyFireballFlight,
  kActionEffectPhase_LightningActive,
  kActionEffectPhase_BossLightningStrike,
  kActionEffectPhase_BossLightningImpact,
  kActionEffectPhase_SwordBeamFlight,
  kActionEffectPhase_MarahnaFireballOrb,
  kActionEffectPhase_MarahnaFireballSplit,
  kActionEffectPhase_MarahnaSnakeFireballShot,
  kActionEffectPhase_MarahnaLightningActive,
  kActionEffectPhase_MarahnaBossLightningCharge,
  kActionEffectPhase_MarahnaBossLightningOrb,
  kActionEffectPhase_MarahnaBossLightningBolt,
  kActionEffectPhase_MarahnaBossLightningGroundCharge,
  kActionEffectPhase_AitosLavaPit,
  kActionEffectPhase_AitosLavaFireballFlight,
  kActionEffectPhase_AitosStatueFireBreath,
  kActionEffectPhase_AitosMoltenRockFlight,
  kActionEffectPhase_AitosWaterSplash,
  kActionEffectPhase_AitosWaterfallFlow,
  kActionEffectPhase_AitosWaterfallMist,
  kActionEffectPhase_AitosLavaReservoir,
  kActionEffectPhase_MinotaurAxeFlight,
  kActionEffectPhase_FlamingWheelBody,
  kActionEffectPhase_FlamingWheelProjectileFlight,
  kActionEffectPhase_IceDragonIceBallFlight,
  kActionEffectPhase_TanzaraProjectileFlight,
  kActionEffectPhase_CentaurStaffCharge,
  kActionEffectPhase_NorthwallMagicCharge,
  kActionEffectPhase_NorthwallMagicFall,
  kActionEffectPhase_NorthwallMagicImpact,
  kActionEffectPhase_ForestCanopyLight,
  kActionEffectPhase_CaveEnvironment,
  kActionEffectPhase_BloodpoolEnvironment,
  kActionEffectPhase_CastleEnvironment,
  kActionEffectPhase_Count,
} ActionEffectPhase;

/* Which structural part of a spell an instance is. Most spells are N
 * equivalent clones (Body); Magical Light is the exception the investigation
 * flags — a stationary centre flare plus two mirrored 16x224 beam columns,
 * which want completely different styling from each other. */
typedef enum ActionEffectRole {
  kActionEffectRole_Body = 0,
  kActionEffectRole_Centre,
  kActionEffectRole_Column,
  kActionEffectRole_Count,
} ActionEffectRole;

/* Action spell parts are emitted into an authentic OBJ priority band. The
 * enhanced pass is currently an intentional world-light overlay (above the
 * already-composited world, below HUD/HD UI), but retaining the source band
 * lets the diorama projection use the exact same authored plane shape and
 * leaves a clean path to priority-aware masking later. */
typedef enum ActionEffectRenderLayer {
  kActionEffectRenderLayer_WorldOverlay = 0,
  /* Environmental accents attached to BG1. Flat presentation clips these
   * through the PPU winner mask for BG1's owning screen; Diorama inserts them
   * immediately after the resolved BG1-low plane so later OBJ bands occlude
   * them exactly like the source wall art. */
  kActionEffectRenderLayer_Bg1Plane,
  /* Environmental accents that belong inside the captured BG2 plane. Flat
   * presentation clips these through the PPU's BG2-winner mask; Diorama
   * inserts them immediately after the resolved BG2 draw. */
  kActionEffectRenderLayer_Bg2Plane,
  /* Camera-local atmospheric cover for an intentionally unavailable Diorama
   * BG2 extension. Unlike the source veil, this is unmasked inside the
   * after-BG2 callback so later BG1/OBJ planes remain in front. */
  kActionEffectRenderLayer_Atmosphere,
  /* Side-view Aitos Act-2 lava lips are priority-1 BG1 tiles. Keep their
   * lighting immediately after that exact band instead of projecting through
   * BG1-low and submitting it as a late world overlay. */
  kActionEffectRenderLayer_Bg1HighPlane,
  /* Alpha-blended foliage/mist behind foreground terrain, after BG2 lighting. */
  kActionEffectRenderLayer_Bg2Alpha,
  /* Surface illumination after the scene, beneath the flat HUD. */
  kActionEffectRenderLayer_ForegroundLight,
  /* Fillmore cave water belongs to BG2 priority-1, including its authored depth. */
  kActionEffectRenderLayer_Bg2HighPlane,
  /* Short-lived alpha-blended clouds at scenery contact points. */
  kActionEffectRenderLayer_WorldDust,
  /* Low temple mist behind actors: after BG1 in Diorama, winner-masked in flat. */
  kActionEffectRenderLayer_Bg1Mist,
  /* Low shoreline mist between low scenery and high-priority water/terrain. */
  kActionEffectRenderLayer_Bg2HighAlpha,
  /* Explicit receiver lighting retains multiplicative blend on scenery. */
  kActionEffectRenderLayer_Bg1Light,
  /* Detached combat smoke, alpha blended and controlled by Particles. */
  kActionEffectRenderLayer_WorldSmoke,
  /* Background weather is composited into the sky source before its blur. */
  kActionEffectRenderLayer_Bg2Weather,
  /* Wall-attached alpha particles share the background source's filtering. */
  kActionEffectRenderLayer_Bg2SourceAlpha,
  /* Voxel banks between the recessed terrain and both native cloud bands. */
  kActionEffectRenderLayer_Bg1RearMist,
  kActionEffectRenderLayer_Count,
} ActionEffectRenderLayer;

/* Diorama rooms can shape BG1 and each OBJ priority band independently. Keep
 * the source plane with the captured effect so presentation projects a torch
 * with its wall and an action object with its authentic OBJ band. Flat-mode
 * geometry uses the same camera adapter, then BG-local render layers apply
 * their PPU winner masks during composition. */
typedef enum ActionEffectProjectionPlane {
  kActionEffectProjectionPlane_Obj = 0,
  kActionEffectProjectionPlane_Bg1,
  kActionEffectProjectionPlane_Bg2,
  kActionEffectProjectionPlane_Bg1High,
  kActionEffectProjectionPlane_Bg2High,
  /* Directional atmosphere inserted between the scenery layers. It uses
   * their mean camera and BG2's finite projected footprint. */
  kActionEffectProjectionPlane_BetweenBackgrounds,
} ActionEffectProjectionPlane;

typedef enum ActionEffectGeometryKind {
  kActionEffectGeometry_None = 0,
  kActionEffectGeometry_Point,
  kActionEffectGeometry_Rect,
  kActionEffectGeometry_Segment,
} ActionEffectGeometryKind;

typedef struct ActionEffectLocalPoint {
  float x, y;
} ActionEffectLocalPoint;

typedef struct ActionEffectLocalRect {
  float x0, y0, x1, y1;
} ActionEffectLocalRect;

typedef struct ActionEffectLocalSegment {
  float x0, y0, x1, y1;
} ActionEffectLocalSegment;

typedef struct ActionEffectGeometry {
  uint8_t kind;
  union {
    ActionEffectLocalPoint point;
    ActionEffectLocalRect rect;
    ActionEffectLocalSegment segment;
  } data;
} ActionEffectGeometry;

enum {
  /* Seven is the whole action-magic cohort ($06A0-$0820), not a Fire count.
   * Fire/Aura/Stardust use four slots; Light uses the final three. */
  kActionEffectMaxInstances = 7,
  kActionEffectObserverTrackCount = 7,
  kActionSceneEffectMaxInstances = 16,
  /* Map-derived accents have their own capture/render budget. The measured
   * Aitos waterfall window holds 14 platform splashes plus one BG2 veil and
   * one bottom-mist record. Fillmore's lower temple needs up to fourteen floor runs,
   * seven ambient fields and six contact bursts. These host records never
   * consume native objects or the separate 16-record actor-effect budget. */
  kActionSceneDecorationMaxInstances = 27,
  /* Room-wide authored sources need editing headroom beyond the shipped
   * compositions. Geometry stays independently bounded below, so additional
   * small sources do not enlarge the per-batch render budget. */
  kActionAuthoredMaxInstances = 96,
  kActionAuthoredMaxVertices = 4096,
  kActionAuthoredMaxIndices = 24576,
  kActionFlowerMaxPlants = 24,
  kActionFlowerVerticesPerPlant = 42, /* Stem, bloom and optional centre: three clipped quads. */
  kActionMistRainbowColumns = 8, kActionMistRainbowRows = 6,
  kActionMistSparklesPerStrand = 4,
  kActionCloudInteriorLayers = 3,
  kActionCloudMaxGaps = 8,
  kActionSceneEffectObserverTrackCount = 80,
  kActionEffectObjPriorityCount = 4,
  kActionLandingDustMaxPuffs = 6,
  kActionLandingDustLifetime = 48,
  kActionLandingDustPatchCount = 2*kActionLandingDustMaxPuffs,
  kActionFireballSmokeMaxPuffs = 96,
  kActionFireballSmokeLifetime = 144,
  kActionFireballSmokeInterval = 4,
  /* Collision-derived floor runs, including spike bases, share one bounded mist draw. */
  kActionTempleMistMaxSpans = 14,
  kActionEffectFlag_Visible = 1 << 0,
  kActionEffectFlag_FlipHorizontal = 1 << 1,
  kActionEffectFlag_FlipVertical = 1 << 2,
  /* Internal projection flag: the renderer has already clipped each mesh
   * triangle to finite source bounds, including interpolated vertex colors. */
  kActionEffectFlag_ClippedMesh = 1 << 3,
  kActionEffectFlag_ClipToRect = 1 << 4,
  /* Capture-side feature gate for actor lighting moved into scenery passes;
   * trails still follow the independently enabled particle setting. */
  kActionEffectFlag_LightingOff = 1 << 5,
  /* Project the whole BG2 effect through its source row. Airborne light and
   * clouds stay attached to a fixed layer point across independent water
   * raster bands; surface effects instead retain per-row projection. */
  kActionEffectFlag_StaticAnchor = 1 << 6,
};

/* Captured values; zero active preserves the original recipe byte-for-byte.
 * Reach is currently meaningful only for the torch's environmental spill. */
enum { kActionReceiver_Scenery=1, kActionReceiver_Player=2, kActionReceiver_Enemies=4 };
typedef struct ActionEffectTuning {
  float intensity, reach;
  float illumination; /* Incoming light only; unset inherits the family response. */
  /* Native source resize also scales motion/puff sizes outside its rectangle.
   * Zero means the unchanged source, like an absent sparse shape override. */
  float source_width_scale, source_height_scale;
  uint32_t color;
  uint8_t active;
  uint8_t light_receivers, dim_receivers, light_receivers_set, dim_receivers_set;
  uint8_t illumination_set;
} ActionEffectTuning;

/* Authored motes only. Travel is world pixels per particle cycle; spread is
 * the fraction of emission width, independent of particle size. */
typedef struct ActionEffectParticleStyle {
  float size_min, size_max, travel_x, travel_y, wander, spread;
  uint32_t seed, color_end;
  uint8_t active;
} ActionEffectParticleStyle;

/* Shared authoring parameters, expressed in game pixels and gameplay ticks.
 * Particle areas use density per 256px world cell, independent of camera size.
 * Pattern numbers are serialized by name, never by C structure layout. */
typedef enum ActionParticlePattern {
  kActionParticle_Motes,
  kActionParticle_Dust,
  kActionParticle_Leaves,
  kActionParticle_Snow,
  kActionParticle_Sand,
  kActionParticle_Insects,
  kActionParticle_Scarabs,
  kActionParticle_Sparks,
  kActionParticle_Glints,
  kActionParticle_WaterGlints,
  kActionParticle_IceCrystals,
  kActionParticle_Butterflies,
  kActionParticle_Count,
} ActionParticlePattern;
enum { kActionParticleCellSize=256, kActionParticleMaxCells=64, kActionContourMaxPoints=16,
  kActionFieldWakeCount=2, kActionGroundWakeGrains=12, kActionGroundWakePuffs=6,
  kActionGroundCoverColumns=kActionContourMaxPoints+3*kActionFieldWakeCount,
  kActionAuroraSegments=32, kActionAuroraMaxCurtains=3,
  kActionSkyMaxStars=64, kActionSkyHazeSegments=16,
  kActionSkySamples=kActionSkyMaxStars+(kActionSkyHazeSegments+1)*3 };
typedef enum ActionGlowStyle {
  kActionGlow_Insects, kActionGlow_Wisps, kActionGlow_Moss, kActionGlow_Count,
} ActionGlowStyle;
typedef struct ActionCloudLightStyle {
#define CLOUD_PROPERTY(member,key,value,low,high) float member;
#include "action_cloud_light_properties.inc"
#undef CLOUD_PROPERTY
} ActionCloudLightStyle;
typedef struct ActionStormStyle {
  float parallax_x; /* Fraction of playfield camera travel; unset keeps BG2's rate. */
  uint16_t ground_colors; /* Palette-index mask; zero leaves the strike airborne. */
  uint8_t ground_palette, parallax_set;
} ActionStormStyle;
typedef struct ActionEffectFieldStyle {
  ActionCloudLightStyle cloud;
  ActionStormStyle storm;
  struct { uint16_t colors; uint8_t palettes; } sky;
  float angle, fan, softness, drift, amplitude;
  float thickness; /* Fan strand width multiplier; zero retains legacy width. */
  float fade_in; /* Fan source feathering as a fraction of its reach; zero keeps a hard opening. */
  float scatter, bounce; /* Air scattering/sky haze; canopy short surface return. */
  uint8_t textured; /* Cloud bank uses the shared wispy density mask. */
  uint8_t bare; /* Foliage: tapered woody fibers without leaves or atlas stencils. */
  uint8_t flowers; /* Foliage: small plants rooted in captured BG1 floor spans. */
  uint8_t flower_style; /* 0 mixed, 1 open flowers, 2 bells, 3 buds. */
  uint8_t petals; /* Release a bounded pair when a moving body brushes flowers. */
  uint8_t crown; /* Textured foliage uses broad leaf crowns instead of vines. */
  uint8_t opening; /* Fan is an authored enclosure aperture: light, frost and wind share it. */
  float rolling, wake,
      canopy_response; /* Textured floor mist: billows, body wakes, canopy scattering. */
  float volume; /* Rolling clouds: rounded, internally shaded billows; zero preserves wispy mist. */
  float voxel_depth; /* Mist depth as a floor fraction. Zero keeps the narrow band. */
  uint8_t voxel_cloud_gap_count;
  /* Ordered BG1 world-X openings. Native cloud augmentation leaves these
   * columns clear through its entire depth, including its front overlay. */
  struct {float x0,x1;} voxel_cloud_gaps[kActionCloudMaxGaps];
  float rainbow; /* View/light-angle spectral response of spray; zero adds no geometry. */
  float sparkle; /* Small sunlit droplets following moving mist density; zero adds no geometry. */
  float carry; /* Ground dust: downwind distance over which lifted dust settles. */
  float ground_depth; /* Dense, compressible cover above a traced path; zero keeps airy drift. */
  float ground_width; /* Visible top face extending behind the walking edge, in game pixels. */
  float gust, activity; /* Shared wind envelope; active fraction of a particle cycle. */
  uint8_t plume; /* Textured clouds rise from the bottom centre in intermittent puffs. */
  uint8_t debris, landing; /* Falling grit; landing 0 none, 1 dust, 2 molten splash. */
  float twinkle; /* Grain/star highlights or slow light variation; never changes geometry/motion. */
  float chorus, trail; /* Glow clusters: loose answering pulses, short wisp trails. */
  uint8_t glow_style, ripple; /* Drip water landing or soft-light water-ripple motion. */
  uint8_t shadows; /* Placed torch/fan spill uses the scenery shadow mask. */
  uint8_t strands, pattern, placement,
      point_count; /* Placement: 0 background, 1 playfield, 2 foreground, 3 high BG2. */
  struct {float x,y;} points[kActionContourMaxPoints];
  /* Exposure boxes keep legacy intensity-based dimming when unset. */
  float brightness, fade[4]; /* left, top, right, bottom; world pixels */
  uint8_t brightness_set;
} ActionEffectFieldStyle;

typedef struct ActionEffectInstance {
  uint32_t generation;
  uint32_t pulse_generation;
  uint16_t record_address;
  int16_t world_x, world_y;
  int16_t velocity_x, velocity_y;
  /* Raw composition collision bounds after flip selection. Most actors store
   * unsigned distances from the hot point, but the player sword beam carries
   * signed header offsets here; presentation must use geometry instead. */
  uint16_t left_extent, top_extent, right_extent, bottom_extent;
  uint16_t composition;
  /* Tagged by kind: native actor identity, environmental room/style, or the
   * landing cloud's strength. Same storage; never interpret across kinds. */
  union {
    uint16_t visual;
    uint16_t environment_room;
    uint16_t dust_strength;
  };
  uint16_t animation_state;
  uint16_t animation_index;
  uint16_t flip_attributes;
  uint16_t age_ticks;
  uint16_t phase_ticks;
  uint16_t pulse_ticks;
  /* Validated source bits, interpreted by kind: cave wet anchors, castle
   * sources within the room, or water strips. Zero means no active sources. */
  uint16_t source_mask;
  uint8_t kind;
  uint8_t phase;
  uint8_t role;
  uint8_t flags;
  uint8_t obj_priority;
  uint8_t render_layer;
  uint8_t projection_plane;
  ActionEffectGeometry geometry;
  /* Optional finite scenery bounds in effect-local coordinates. Independent
   * parallax can otherwise move atmosphere over outside-world padding. */
  ActionEffectLocalRect clip_rect;
  ActionEffectTuning tuning;
  uint16_t particle_count, particle_lifetime;
  ActionEffectParticleStyle particle_style;
  ActionEffectFieldStyle field_style;
  /* Captured first terrain intersections, measured in path segments. No
   * borrowed tile/VRAM data survives into a render packet. */
  struct { float end[4]; uint8_t valid; } storm_contact;
  /* Owned clear-sky coverage at fixed stars and haze vertices. No artwork
   * pointers or renderer history survive the environment capture. */
  struct { uint8_t alpha[kActionSkySamples], valid; } sky_visibility;
} ActionEffectInstance;

/* Diagnostic payload: the raw identity of a cohort slot that was ACTIVE while
 * the controller was live but which no spell rule matched. Nothing renders
 * from this — it exists so a single play session can correct the rule table
 * against real WRAM instead of against the ROM analysis it was written from.
 * Fire's rules are measured; the other three are transcribed and unproven. */
typedef struct ActionEffectUnmatched {
  uint16_t record_address;
  uint16_t status;
  uint16_t animation_address;
  uint16_t animation_state;
  uint16_t visual;
  uint16_t composition;
  uint16_t flip_attributes;
  uint8_t animation_bank;
} ActionEffectUnmatched;

typedef struct ActionEffectFrame {
  uint16_t game_frame;
  uint8_t controller_kind;
  uint8_t effect_count;
  uint8_t visible_count;
  ActionEffectInstance effects[kActionEffectMaxInstances];
  uint8_t unmatched_count;
  ActionEffectUnmatched unmatched[kActionEffectMaxInstances];
} ActionEffectFrame;

/* Non-spell scene effects use the same renderer-independent instance contract,
 * but remain a separate frame. Dynamic actors and map-derived decorations have
 * independent bounded lists: a dense camera window must never evict actor
 * effects. Each list fails closed independently if its own capture would be
 * partial. */
enum { kActionMoonlightMaxOccluders = 2048 };
/* Exact opaque BG1-low pixel runs merged into world-space rectangles. Keep
 * silhouettes, not camera-space ray hits: presentation has the actual BG1/BG2
 * transforms, including their different Diorama depths. */
typedef struct ActionMoonlightOccluder {
  int16_t x0, y0, x1, y1;
} ActionMoonlightOccluder;
typedef struct ActionMoonlightOcclusion {
  ActionMoonlightOccluder rectangles[kActionMoonlightMaxOccluders];
  uint16_t count;
  uint8_t valid;
} ActionMoonlightOcclusion;

enum {
  kActionBloodpoolMaxTimber = 64, kActionBloodpoolMaxPosts = 32,
  kActionBloodpoolWaterScrollFirstRow = 127, kActionBloodpoolWaterScrollRows = 96,
};
typedef struct ActionBloodpoolTimber {
  int16_t x0, x1, y, drip_x, drip_y, landing_y;
  uint8_t water_landing;
} ActionBloodpoolTimber;
/* Native timber footprint and its bottom edge, in world pixels. Separate
 * neighboring posts remain separate even when their centers are only 8px apart. */
typedef struct ActionBloodpoolPost {
  int16_t x0, x1, y;
} ActionBloodpoolPost;
typedef struct ActionBloodpoolDetails {
  ActionMarshField field;
  bool field_valid;
  ActionBloodpoolTimber timber[kActionBloodpoolMaxTimber];
  ActionBloodpoolPost posts[kActionBloodpoolMaxPosts];
  /* Completed frame's native BG2 HDMA offsets. Rows after the table retain
   * its final entry, just like extended background scanout. */
  uint16_t water_scroll[kActionBloodpoolWaterScrollRows];
  uint8_t water_scroll_valid;
  uint8_t timber_count, post_count, valid;
} ActionBloodpoolDetails;

/* At most 33 columns for an unaligned 512px-wide painted area. Owned values,
 * never pointers into mutable editor documents or live gameplay memory. */
enum { kActionAuthoredFloorMaxSpans = 33, kActionAuthoredFloorVerticesPerSpan = 45,
       kActionCanopyMaxSpans = 24 };
typedef struct ActionEffectFloorSpan { float x0, x1, y, height; } ActionEffectFloorSpan;
typedef struct ActionEffectFloorField {
  unsigned count;
  ActionEffectFloorSpan spans[kActionAuthoredFloorMaxSpans];
} ActionEffectFloorField;

/* Sparse, captured native-member shapes. Stable catalogue IDs never depend on
 * visibility, array order in a camera window, or native actor allocation. */
enum { kActionNativeMemberMax = 64 };
typedef struct ActionNativeMember {
  uint8_t kind, index, enabled;
  uint8_t light_receivers, light_receivers_set;
  float offset_x, offset_y, width_scale, length_scale, angle;
  float intensity;
  uint32_t color;
} ActionNativeMember;
typedef struct ActionNativeMembers {
  unsigned count;
  ActionNativeMember records[kActionNativeMemberMax];
} ActionNativeMembers;

/* Small owned samples normally survive projectile retirement. A stopped source
 * freezes its own trail until hidden or retired; generations prevent slot reuse
 * from inheriting it. Oldest puffs are discarded if the cosmetic pool fills. */
typedef struct ActionFireballSmokePuff {
  uint32_t seed;
  uint32_t source_generation;
  uint16_t source_address;
  int16_t x, y;
  uint16_t age;
  uint8_t priority;
  uint8_t frozen;
} ActionFireballSmokePuff;

typedef struct ActionFireballSmoke {
  ActionFireballSmokePuff puffs[kActionFireballSmokeMaxPuffs];
  uint8_t count;
  /* Captured BG1-to-BG2 translation for camera-independent moon-ray tint. */
  int16_t camera_delta_x, camera_delta_y;
  uint16_t clock;
} ActionFireballSmoke;

enum {kActionNativeBubbleMax=64};
typedef struct ActionNativeBubbleEvent {
  uint32_t owner,seed;
  int16_t x,y;
  uint8_t age,cadence;
} ActionNativeBubbleEvent;
typedef struct ActionTrunkBarkEvent {
  float x,y;
  uint16_t born;
  uint32_t seed;
  bool valid;
} ActionTrunkBarkEvent;
typedef struct ActionTrunkLandingTrack {
  uint32_t generation;
  int address,x,y,feet,fall,impact;
} ActionTrunkLandingTrack;
typedef struct ActionTrunkObserver {
  bool valid;
  uint8_t room;
  uint16_t clock;
  uint32_t revision;
  unsigned count;
  ActionTrunkLandingTrack tracks[kActionEffectActorMax];
  ActionTrunkBarkEvent events[8];
} ActionTrunkObserver;

typedef struct ActionSceneEffectFrame {
  uint16_t game_frame;
  /* Convert foreground world samples to the fixed-point background light field. */
  float bg1_to_bg2_x, bg1_to_bg2_y;
  /* Nonzero only on the temporary frame used to build one actor light map. */
  uint8_t light_receiver;
  uint8_t effect_count;
  uint8_t visible_count;
  uint8_t overflow;
  uint8_t actor_count;
  ActionEffectActor actors[kActionEffectActorMax];
  DioramaTrunkSettings trunk;
  ActionTrunkBarkEvent trunk_bark[8];
  ActionWoodlandEvent woodland[kActionWoodlandMaxEvents];
  ActionEffectInstance effects[kActionSceneEffectMaxInstances];
  uint8_t decoration_count;
  uint8_t decoration_visible_count;
  uint8_t decoration_overflow;
  ActionEffectInstance decorations[kActionSceneDecorationMaxInstances];
  uint8_t authored_count;
  ActionEffectInstance authored[kActionAuthoredMaxInstances];
  /* Definition identity is shared by attached instances; generation remains
   * independently seeded by the observed actor's lifetime. */
  uint32_t authored_sources[kActionAuthoredMaxInstances];
  ActionEffectFloorField authored_floor[kActionAuthoredMaxInstances];
  ActionMoonlightOcclusion moonlight;
  ActionMoonlightOcclusion scenery;
  ActionBloodpoolDetails bloodpool;
  ActionFireballSmoke fireball_smoke;
  uint8_t native_bubble_count;
  ActionNativeBubbleEvent native_bubbles[kActionNativeBubbleMax];
  ActionNativeMembers members;
  /* Owned recipe data. Queued/retained frames never borrow editable documents. */
  ActionRayField ray_field;
  uint8_t ray_field_valid;
  ActionSurfaceField surface_fields[kActionSurfaceFieldKinds];
  uint8_t surface_fields_valid;
  ActionProjectileField projectile_fields[kActionProjectileFieldKinds];
  uint8_t projectile_fields_valid;
  ActionArcField arc_fields[kActionArcFieldKinds];
  uint8_t arc_fields_valid;
  ActionGlowField glow_field;
  bool glow_field_valid;
  ActionCastleField castle_field;
  bool castle_field_valid;
  ActionMoonField moon_field;
  bool moon_field_valid;
  ActionWaterField water_field;
  uint8_t water_field_valid;
  ActionAtmosphereField atmosphere_field;
  uint8_t atmosphere_field_valid;
} ActionSceneEffectFrame;

/* Observer state is explicit so savestate/restart boundaries can reset it and
 * tests do not depend on process-global history. pulse_key is capture-private:
 * future repeated-launch spells can advance pulse_generation without ending
 * the actor's outer generation. */
typedef enum ActionSceneEffectFamily {
  kActionSceneFamily_None,
#define SCENE_RULE(name, kind, match, phase, room, ownership, dependency, clock, predecessor) \
  kActionSceneFamily_##name,
#include "action_scene_effect_rules.inc"
#undef SCENE_RULE
  kActionSceneFamily_Count
} ActionSceneEffectFamily;

typedef struct ActionEffectObserverTrack {
  uint32_t generation;
  uint32_t pulse_generation;
  uint16_t age_ticks;
  uint16_t phase_ticks;
  uint16_t pulse_ticks;
  uint16_t pulse_key;
  /* Scene-only continuity sample. Spell tracks leave continuity_valid clear;
   * their controller/cohort contract supplies the outer lifetime. */
  uint32_t continuity_key;
  int16_t last_world_x;
  int16_t last_world_y;
  int16_t last_velocity_x;
  int16_t last_velocity_y;
  uint8_t kind;
  uint8_t phase;
  uint8_t active;
  uint8_t continuity_valid;
  uint8_t scene_family;
} ActionEffectObserverTrack;

/* Producer-owned contact history and detached, bounded landing events. */
typedef struct ActionLandingDustTrack {
  uint16_t source, animation;
  int16_t x, y, feet_y;
  uint8_t descent, impact, valid;
} ActionLandingDustTrack;

typedef struct ActionLandingDustPuff {
  uint32_t generation;
  uint16_t born, record_address;
  int16_t x, y;
  uint8_t strength, active;
} ActionLandingDustPuff;

typedef struct ActionLandingDustState {
  uint32_t next_generation;
  uint16_t clock;
  uint8_t valid;
  ActionLandingDustTrack tracks[kActionSceneEffectObserverTrackCount];
  ActionLandingDustPuff puffs[kActionLandingDustMaxPuffs];
  /* A patch stays depleted after its visible cloud has settled. Shared by
   * actors so an enemy and the player cannot repeatedly stir the same patch. */
  struct { int16_t x, y; uint16_t remaining; } patches[kActionLandingDustPatchCount];
} ActionLandingDustState;

typedef struct ActionEffectObserver {
  uint32_t next_generation;
  uint32_t next_pulse_generation;
  /* Map-backed emitters have no actor slot from which to derive a lifecycle
   * clock. Seed this from the authentic game frame on action entry, then
   * advance it only by gameplay ticks so native pause cannot animate torches
   * or lava while their source BG is frozen. */
  uint16_t scene_clock;
  uint8_t scene_clock_valid;
  /* Scene actor generations are room-local even when adjacent rooms reuse the
   * same action slot, retained source, and loaded animation family. */
  uint8_t scene_map_group;
  uint8_t scene_map_number;
  uint8_t scene_map_valid;
  uint32_t next_actor_generation;
  ActionEffectActorTrack actor_tracks[kActionEffectActorMax];
  ActionLandingDustState landing_dust;
  ActionTrunkObserver trunk;
  ActionWoodlandObserver woodland;
  ActionFireballSmoke fireball_smoke;
  ActionEffectObserverTrack tracks[kActionEffectObserverTrackCount];
  ActionEffectObserverTrack
      scene_tracks[kActionSceneEffectObserverTrackCount];
} ActionEffectObserver;

void ActionEffectObserver_Reset(ActionEffectObserver *observer);

/* elapsed_ticks is the producer's clamped action-gameplay-tick delta. Passing
 * zero makes both native pause and host re-present captures idempotent;
 * particle clocks cannot advance merely because an emulated frame ran. */
void ActionEffects_CaptureFrame(ActionEffectObserver *observer,
                                ActionEffectFrame *dst,
                                const uint8_t *wram, size_t wram_size,
                                unsigned elapsed_ticks);

/* Captures exact, measured scene identities used by the enhanced action pass:
 * Bloodpool/Marahna/Death-Heim-Viper BG1 torches, Aitos lava/water signatures,
 * measured enemy projectile families, the vertical trap, linked Marahna
 * lightning, Wizard/Viper lightning in both native and Death Heim rooms, the
 * Minotaur axe, Flaming Wheel body, Ice Dragon balls, Tanzara projectile
 * allowlist, global player sword beam, and exact two-child Aitos boss sword
 * volley. Unknown objects are ignored;
 * presentation never guesses from pixels or palette colours. */
void ActionSceneEffects_CaptureFrameFiltered(ActionEffectObserver *observer,
    ActionSceneEffectFrame *dst, const uint8_t *wram, size_t wram_size,
    unsigned elapsed_ticks, bool voxel, bool native_glow,
    const ActionSurfaceField *const *surfaces);
void ActionSceneEffects_CaptureFrame(ActionEffectObserver *observer,
                                     ActionSceneEffectFrame *dst,
                                     const uint8_t *wram, size_t wram_size,
                                     unsigned elapsed_ticks);

/* Optional ambient additions, called after scene observation advances its
 * gameplay clock. The caller skips this work when Environmental effects is
 * off; it reads only WRAM and appends to the bounded decoration list. */
/* Skip a replaced bundled field before capture, rather than building it and
 * discarding its aggregate records. Other native families remain independent. */
void ActionEnvironmentalEffects_CaptureFrameFiltered(
    ActionEffectObserver *observer, ActionSceneEffectFrame *dst, const uint8_t *wram,
    size_t wram_size, bool native_ray_field, bool native_water_field, bool native_atmosphere_field,
    bool native_moon_field, bool native_marsh_field, bool native_castle_field);
void ActionEnvironmentalEffects_CaptureFrame(
    ActionEffectObserver *observer, ActionSceneEffectFrame *dst,
    const uint8_t *wram, size_t wram_size);

bool ActionSceneEffects_RoomUsesBg2Decorations(
    const uint8_t *wram, size_t wram_size);

/* Capture-policy predicate for flat presentation. A positive result reserves
 * BG1's overlay slot for an owning-screen winner mask before PPU scanout; the
 * semantic frame still decides whether any matching map decorations exist. */
bool ActionSceneEffects_RoomUsesBg1Decorations(
    const uint8_t *wram, size_t wram_size);

#endif  /* AR_ACTION_EFFECTS_H */
