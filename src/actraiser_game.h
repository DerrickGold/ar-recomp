#ifndef AR_ACTRAISER_GAME_H
#define AR_ACTRAISER_GAME_H

/* Semantic names for ActRaiser state that has already been established in
 * docs/actraiser-1/ram-map.md. Keep uncertain direct-page scratch and polymorphic object
 * fields local to the routine that interprets them. This header is only for
 * meanings that are stable across handwritten game-specific code. */

#include "snesrecomp/game/types.h"
#include "constants.h"

_Static_assert(kActRaiserWramSize == kSnesWramSize,
               "game and bundled runtime must agree on WRAM size");

extern uint8 g_ram[kActRaiserWramSize];

/* The SNES does not clear WRAM at power-on. The reference emulator fills it
 * with $55 and the title sequence depends on that, so boot fills g_ram the
 * same way; until the game initializes its frame counter,
 * kActRaiserWram_GameFrame therefore reads kActRaiserPowerOnGameFrame. */
enum {
  kActRaiserPowerOnWramFill = 0x55,
  kActRaiserPowerOnGameFrame =
      kActRaiserPowerOnWramFill | (kActRaiserPowerOnWramFill << 8),
};

typedef enum ActRaiserMapGroup {
  kActRaiserMapGroup_NonAction = 0x00,
  kActRaiserMapGroup_Fillmore = 0x01,
  kActRaiserMapGroup_Bloodpool = 0x02,
  kActRaiserMapGroup_Kasandora = 0x03,
  kActRaiserMapGroup_Aitos = 0x04,
  kActRaiserMapGroup_Marahna = 0x05,
  kActRaiserMapGroup_Northwall = 0x06,
  kActRaiserMapGroup_DeathHeim = 0x07,
  kActRaiserMapGroup_Ending = 0x08,
} ActRaiserMapGroup;

typedef enum ActRaiserNonActionMap {
  kActRaiserNonActionMap_Title = 0x00,
  kActRaiserNonActionMap_Fillmore = 0x01,
  kActRaiserNonActionMap_Bloodpool = 0x02,
  kActRaiserNonActionMap_Kasandora = 0x03,
  kActRaiserNonActionMap_Aitos = 0x04,
  kActRaiserNonActionMap_Marahna = 0x05,
  kActRaiserNonActionMap_Northwall = 0x06,
  kActRaiserNonActionMap_SkyPalace = 0x07,
  kActRaiserNonActionMap_Temple = 0x08,
  kActRaiserNonActionMap_WorldMap = 0x09,
} ActRaiserNonActionMap;

enum {
  kActRaiserActionMapGroup_First = kActRaiserMapGroup_Fillmore,
  kActRaiserActionMapGroup_Last = kActRaiserMapGroup_DeathHeim,
  kActRaiserSimulationTown_First = kActRaiserNonActionMap_Fillmore,
  kActRaiserSimulationTown_Last = kActRaiserNonActionMap_Northwall,

  kActRaiserActionTimerInitialDivider = 59,

  kActRaiserDeathHeimMap_Hub = 0x01,
  kActRaiserDeathHeimMap_FirstBoss = 0x02,
  kActRaiserDeathHeimMap_LastBoss = 0x07,
  kActRaiserDeathHeimMap_FinalBoss = 0x08,
  kActRaiserDeathHeimProgress_FinalBossBeaten = 0x07,
};

/* $00:F5F0..F619 changes both tilemap pages under the final-boss fade.
 * Progress is already 7 while the faces are still visible. $0334 is a song
 * selection, so it cannot identify this scenery transition. */
static inline bool ActRaiser_IsDeathHeimCompletionScene(
    uint8 group, uint8 map, uint8 progress, uint8 bg1sc, uint8 bg2sc) {
  return group == kActRaiserMapGroup_DeathHeim &&
      map == kActRaiserDeathHeimMap_Hub &&
      progress >= kActRaiserDeathHeimProgress_FinalBossBeaten &&
      (bg1sc & 0xfc) == 0x64 && (bg2sc & 0xfc) == 0x74;
}

/* Stable low-WRAM state addresses. These are offsets within g_ram's $7E bank
 * mirror, not general SNES bus addresses. */
enum {
  /* Native menu scratch: item-slot selection and yes/no choice, depending on
   * the active menu transaction. The confirmation's low byte is zero for Yes. */
  kActRaiserWram_MenuChoiceScratch = 0x000a,
  kActRaiserWram_MapGroup = 0x0018,
  kActRaiserWram_CurrentMap = 0x0019,
  kActRaiserWram_DestinationMap = 0x001A,
  kActRaiserWram_DestinationMapGroup = 0x001B,
  kActRaiserWram_Lives = 0x001C,
  kActRaiserWram_PlayerHp = 0x001D,
  kActRaiserWram_PlayerMaximumHp = 0x001E,
  kActRaiserWram_WorkingMagicPoints = 0x0021,
  kActRaiserWram_Bg1CameraX = 0x0022,
  kActRaiserWram_Bg1CameraY = 0x0024,
  kActRaiserWram_Bg2CameraX = 0x0026,
  kActRaiserWram_Bg2CameraY = 0x0028,
  kActRaiserWram_Bg1Width = 0x002E,
  kActRaiserWram_Bg1Height = 0x0030,
  kActRaiserWram_Bg2Width = 0x0032,
  kActRaiserWram_Bg2Height = 0x0034,
  /* `$02:B9A3`: BG2 X = BG1 X * numerator / denominator. */
  kActRaiserWram_Bg2HorizontalNumerator = 0x003E,
  kActRaiserWram_Bg2HorizontalDenominator = 0x003F,
  kActRaiserWram_Bg2VerticalNumerator = 0x0040,
  kActRaiserWram_Bg2VerticalDenominator = 0x0041,
  /* Action background decoder state, indexed by
   * layer*kActRaiserBgLayerStateStride (BG1=0, BG2=4). */
  kActRaiserWram_BgMapPage = 0x0046,
  kActRaiserWram_BgTilemapBase = 0x0048,
  kActRaiserWram_BgMetatileTable = 0x0052,
  kActRaiserWram_BgWordMask = 0x0054,
  kActRaiserWram_BgAttributes = 0x006B,
  /* `$02:B363/$02:B3EB` background-asset destinations. Command 5 writes
   * the two byte-swapped 2 KiB metatile tables; command 4 writes page-major
   * metatile-id maps into one 16 KiB bank per layer. Gameplay collision and
   * the native 64x64 ring builder both consume these ranges after loading. */
  kActRaiserWram_Bg1MetatileDefinitions = 0x2100,
  kActRaiserWram_Bg2MetatileDefinitions = 0x2900,
  kActRaiserWram_Bg1Map = 0x8000,
  kActRaiserWram_Bg2Map = 0xC000,
  kActRaiserWram_GameFrame = 0x0088,
  kActRaiserWram_ActionCameraSubject = 0x008A,
  /* Global attributes OR'd into every action-object composition part by
   * $00:8D68. Bits 12-13 are therefore the live OBJ priority for artwork
   * whose authored part word carries priority zero. */
  kActRaiserWram_SpriteAttributeBias = 0x008F,
  kActRaiserWram_HdmaEnableShadow = 0x0092,
  kActRaiserWram_InputHeldHigh = 0x00A0,
  kActRaiserWram_RangedSwordFlag = 0x00E4,
  kActRaiserWram_ActionTimerDivider = 0x00E5,
  kActRaiserWram_ActionTimerLow = 0x00E6,
  kActRaiserWram_ActionTimerHigh = 0x00E7,
  kActRaiserWram_ActionTimerStop = 0x00E8,
  kActRaiserWram_InputEnableMask = 0x00F4,
  kActRaiserWram_MagicCastState = 0x00F8,
  kActRaiserWram_MagicCastTransition = 0x00F9,
  kActRaiserWram_TransitionRequest = 0x00FB,

  /* Glyph delay and $02 continuation clear-versus-retained-row policy. */
  kActRaiserWram_DialogueSpeed = 0x0200,

  kActRaiserWram_SelectedMagic = 0x02AC,
  kActRaiserWram_AngelCurrentSp = 0x0282,
  kActRaiserWram_AngelMaximumSp = 0x0284,
  kActRaiserWram_AngelCurrentHp = 0x0286,
  kActRaiserWram_AngelMaximumHp = 0x0287,
  kActRaiserWram_TownLevel = 0x0291,
  kActRaiserWram_PersistentMagicPoints = 0x0295,
  kActRaiserWram_MagicInventory = 0x0299,

  /* World-navigation ($18/$19 = $00/$09) Mode-7 camera contract. The focus is
   * the canonical world point under screen centre; the current and staged
   * matrices are the exact transforms uploaded by $02:8384. */
  kActRaiserWram_WorldFocusX = 0x0300,
  kActRaiserWram_WorldFocusY = 0x0302,
  kActRaiserWram_WorldMatrixA = 0x0304,
  kActRaiserWram_WorldMatrixB = 0x0306,
  kActRaiserWram_WorldMatrixC = 0x0308,
  kActRaiserWram_WorldMatrixD = 0x030A,
  kActRaiserWram_WorldNextMatrixA = 0x030C,
  kActRaiserWram_WorldNextMatrixB = 0x030E,
  kActRaiserWram_WorldNextMatrixC = 0x0310,
  kActRaiserWram_WorldNextMatrixD = 0x0312,
  kActRaiserWram_WorldRotation = 0x0314,
  kActRaiserWram_WorldZoomCurrent = 0x0316,
  kActRaiserWram_WorldZoomTarget = 0x0318,
  kActRaiserWram_WorldEmergenceState = 0x031A,

  kActRaiserWram_SongSelection = 0x0334,
  /* $01:B6CA clears this, then writes the 1-based entry selected from the
   * seven region table at $01:B73C. Zero means outside every border. The same
   * value owns the world-map label and destination. */
  kActRaiserWram_WorldLocation = 0x0341,
  kActRaiserWram_DeathHeimProgress = 0x0347,
  kActRaiserWram_ProfessionalMode = 0x0349,
  kActRaiserWram_CopRequest = 0x035A,
  kActRaiserWram_BrkSoundRequest = 0x035B,

  kActRaiserWram_ActionObjectTable = 0x06A0,
  kActRaiserWram_MagicController = 0x0860,
  kActRaiserWram_PlayerObject = 0x08A0,
  kActRaiserWram_PlayerPositionX = 0x08A2,
  kActRaiserWram_PlayerPositionY = 0x08A4,
  kActRaiserWram_PlayerVelocityX = 0x08A6,
  kActRaiserWram_PlayerVelocityY = 0x08A8,
  kActRaiserWram_PlayerHandler = 0x08B2,
  kActRaiserWram_PlayerCrest = 0x08BC,
  kActRaiserWram_PlayerBoost = 0x08C4,
  kActRaiserWram_PlayerInvulnerabilityTimer = 0x08C6,
  kActRaiserWram_PlayerFlags = 0x08D0,

  kActRaiserWram_SimFixedRecords = 0x06A0,
  kActRaiserWram_SimWorldRecords = 0x0A00,
  kActRaiserWram_SimCameraTargetX = 0x0AEE,
  kActRaiserWram_SimCameraTargetY = 0x0AF0,
  /* World record indices 6 and 7. The angel is driven by its own subsystem
   * (class $0C is a no-op handler); the arrow is an ordinary world record
   * whose $01:B473 lifetime/culling remains authentic gameplay. */
  kActRaiserWram_SimAngelRecord = 0x0AE4,
  kActRaiserWram_SimAngelArrowRecord = 0x0B0A,

  /* $7F-bank simulation command state. g_ram mirrors $7E:0000-$7F:FFFF,
   * hence the explicit +$10000 host offsets. $7F:9215 is set by the still-
   * unclassified type-$0B picker ($01:93E4), Direct the People's on-screen
   * Building Direction picker ($01:9737), and the shared targeted-miracle
   * picker ($01:975C); their confirm/cancel paths clear it.
   * $7F:7CA1 is the pending world/structure type consumed by the allocation
   * path. The $01:93DC picker stages $000B while Direct the People and the
   * targeted-miracle path both stage $0009, so it is evidence but not a complete
   * picker-operation discriminator. */
  kActRaiserWram_SimPendingWorldType = 0x17CA1,
  kActRaiserWram_SimAimedMapCellX = 0x190E1,
  kActRaiserWram_SimAimedMapCellY = 0x190E5,
  /* Shared miracle lifecycle. These are full $7F mirror addresses, just like
   * the picker and kind fields around them. The presentation snapshot reads
   * them on the game thread; present.c must never read this live state. */
  kActRaiserWram_SimUserMiracleActive = 0x190E9,
  kActRaiserWram_SimMiracleKind = 0x190EB,
  kActRaiserWram_SimMiracleVisualComplete = 0x190F1,
  kActRaiserWram_SimMiracleActorDone = 0x190F3,
  kActRaiserWram_SimPostedMiracleActive = 0x190F5,
  kActRaiserWram_SimMapPickerFlag = 0x19215,
  kActRaiserWram_SimSunPhase = 0x1923E,
};

/* Northwall Act 1's regional impact poses, written by NorthwallExpand in
 * actraiser_action_motion.c and recognized by action_effects.c. These are
 * port-owned $7E workspace slots after the native $5000..$560C boss blob,
 * before graphics/raster RAM at $6000. Only slot starts identify a pose;
 * fixed per-pose addresses keep simultaneous impacts independent. */
enum {
  kActRaiserWram_NorthwallImpactExpansion = 0x5F00,
  kActRaiserNorthwallImpactExpansionStride = 0x40,
  kActRaiserNorthwallImpactExpansionCount = 4,
};

enum {
  kActRaiserTownWorldWidth = 512,
  kActRaiserTownCameraMaximumX = 256,
  kActRaiserTownCameraMaximumY = 0x011F,

  kActRaiserActionObjectStride = 0x40,
  kActRaiserActionObjectCount = 80,
  kActRaiserActionMagicCohortCount = 7,
  kActRaiserSimFixedRecordStride = 0x12,
  kActRaiserSimFixedRecordCount = 48,
  kActRaiserSimWorldRecordStride = 0x26,
  kActRaiserSimWorldRecordCount = 44,

  kActRaiserOamShadow = 0x0380,
  kActRaiserOamLowTableBytes = 0x0200,
  kActRaiserOamHighTable = 0x0580,

  kActRaiserBg1TilemapVram = 0x6000,
  kActRaiserBg2TilemapVram = 0x7000,
  kActRaiserTilemapWords = 0x1000,
  kActRaiserBgLayerStateStride = 4,

  kActRaiserBg1ColumnRecord = 0x3900,
  kActRaiserBg1RowRecord = 0x3A02,
  kActRaiserBg2ColumnRecord = 0x3B04,
  kActRaiserBg2RowRecord = 0x3C06,

  kActRaiserBgLayerMask_Bg1 = 0x01,
  kActRaiserBgLayerMask_Bg2 = 0x02,
  kActRaiserBgLayerMask_Bg1AndBg2 = 0x03,
  kActRaiserPpuLayer_Bg1 = 0,
  kActRaiserPpuLayer_Bg2 = 1,
  kActRaiserPpuLayer_Bg3 = 2,

  kActRaiserActionHudHeight = 40,
  kActRaiserActionHudLeftEnd = 88,
  kActRaiserActionHudRightStart = 168,
  kActRaiserActionHudPlayerRowY = 20,
  kActRaiserActionHudEnemyRowY = 28,
  kActRaiserSimulationHudHeight = 32,
  kActRaiserSimulationHudSplit = 168,
  kActRaiserHudObjOamFirst = 0,
  kActRaiserHudObjOamCount = 4,
  kActRaiserMagicHudFirstTile = 0xD4,
  kActRaiserHudObjUpperY = 0x0B,
  kActRaiserHudObjLowerY = 0x13,
  kActRaiserSimulationHourglassLeftX = 0x94,
  kActRaiserSimulationHourglassRightX = 0x9B,
  kActRaiserSimulationHourglassFirstUpperTile = 0xEC,
  kActRaiserSimulationHourglassFrameCount = 4,
  kActRaiserSimulationHourglassLowerTileOffset = 0x10,
  kActRaiserSimulationHourglassLeftAttr = 0x31,
  kActRaiserSimulationHourglassRightAttr = 0x71,
  kActRaiserSkyPalaceMagicQuadOamCount = 4,
  kActRaiserSkyPalaceMagicWholeOamCount = 1,
  kActRaiserSkyPalaceMagicX = 0x94,
  kActRaiserSkyPalaceMagicY = 0x0B,
  kActRaiserSkyPalaceMagicLeftAttr = 0x39,
  kActRaiserSkyPalaceMagicRightAttr = 0x79,
  kActRaiserSkyPalaceMagicIconSize = 16,

  kActRaiserTransitionRequestBit = 0x80,
  kActRaiserObjectStatus_Inactive = 0x4000,
  kActRaiserObjectStatus_InactiveMask = 0xC000,
  kActRaiserObjectStatus_End = 0x8000,
  kActRaiserObjectStatus_NoDraw = 0x2000,
  kActRaiserObjectStatus_IneligibleMask = 0x4C00,
  kActRaiserObjectFlag_Attacker = 0x0001,
  kActRaiserObjectFlag_OutsideActivation = 0x0400,
  kActRaiserObjectFlip_Horizontal = 0x4000,
  kActRaiserObjectFlip_Vertical = 0x8000,
  kActRaiserObjectFlip_Mask = 0xC000,
  kActRaiserPlayerFlag_Hurt = 0x0008,
  kActRaiserPlayerFlag_Invulnerable = 0x2000,
  kActRaiserPlayerHitProtectionTicks = 0x20, /* $00:9C9A */
  kActRaiserPlayerFlag_InvulnerableHighByte = 0x20,
  kActRaiserUnknownMapGroup = 0xFF,
};

/* The action-stage arrival sequence owns the player slot while the orb falls
 * into the statue and the avatar materializes. $97E4 installs $9832 directly
 * when the final animation completes; $9832 is the first normal handler that
 * reads player input. Keep these lifecycle identities explicit so host-side
 * gameplay extensions do not need a guessed frame timer. */
enum {
  kActRaiserPlayerHandler_ArrivalApproach = 0x97A6,
  kActRaiserPlayerHandler_ArrivalTransformFirst = 0x97C9,
  kActRaiserPlayerHandler_ArrivalTransformFinal = 0x97E4,
  kActRaiserPlayerHandler_GroundControl = 0x9832,
  kActRaiserPlayerHandler_LastControl = 0x9BEE,
};

static inline int ActRaiser_PlayerControlHandler(uint16 handler) {
  return handler >= kActRaiserPlayerHandler_GroundControl &&
         handler <= kActRaiserPlayerHandler_LastControl;
}

static inline int ActRaiser_PlayerArrivalAnimationActive(uint16 handler) {
  return handler == kActRaiserPlayerHandler_ArrivalApproach ||
         handler == kActRaiserPlayerHandler_ArrivalTransformFirst ||
         handler == kActRaiserPlayerHandler_ArrivalTransformFinal;
}

/* Only the widescreen extension is gated. The authentic 256px activation
 * window remains live throughout the arrival sequence, preserving original
 * enemy and scripted-object timing. */
static inline int ActRaiser_ShouldUseWideActionActivation(
    int wide_activation_enabled, uint16 player_handler) {
  return wide_activation_enabled &&
         !ActRaiser_PlayerArrivalAnimationActive(player_handler);
}

/* Aitos Act 2's fire-breathing statue hazards are ordinary action records
 * whose visible animation comes from the room's $7E:4000 graphics blob. In a
 * vertically extended Diorama viewport they can be drawn while the authentic
 * 224-line activation test still leaves $0400 set, freezing a visible flame.
 * Keep the exception keyed by all three stable scopes: room, retained spawn
 * source, and loaded animation source. Priority is deliberately absent; it is
 * render state, not actor identity. */
static inline int ActRaiser_IsAitosStatueFireActor(
    uint8 map_group, uint8 map_number, uint16 source_descriptor,
    uint16 animation_address, uint8 animation_bank) {
  return map_group == kActRaiserMapGroup_Aitos && map_number == 0x06 &&
      (source_descriptor == 0xD5B1 || source_descriptor == 0xD5C0) &&
      animation_address == 0x4000 && animation_bank == 0x7E;
}

/* $02:B030 derives the authentic horizontal camera directly from the selected
 * subject: centre it at x=128, then clamp to the native world interval. The
 * presentation-aware camera can sit `before`/`after` pixels inside that
 * interval, so camera-relative 0..256 is not necessarily the authentic view. */
static inline uint16 ActRaiser_AuthenticActionCameraX(
    uint16 subject_world_x, uint16 world_width) {
  if (subject_world_x < kActRaiserAuthenticWidth / 2)
    return 0;
  const uint16 candidate =
      (uint16)(subject_world_x - kActRaiserAuthenticWidth / 2);
  const uint16 maximum = world_width >= kActRaiserAuthenticWidth
      ? (uint16)(world_width - kActRaiserAuthenticWidth) : 0;
  return candidate < maximum ? candidate : maximum;
}

/* Stable layout of one $40-byte action object. Some fields are polymorphic
 * outside the animation/sprite pipeline; these names describe the established
 * rendering contract shared by the authentic OAM builder and host observers. */
typedef enum ActRaiserActionObjectField {
  kActRaiserActionObject_Status = 0x00,
  kActRaiserActionObject_WorldX = 0x02,
  kActRaiserActionObject_WorldY = 0x04,
  kActRaiserActionObject_VelocityX = 0x06,
  kActRaiserActionObject_VelocityY = 0x08,
  kActRaiserActionObject_LeftExtent = 0x0A,
  kActRaiserActionObject_TopExtent = 0x0C,
  kActRaiserActionObject_RightExtent = 0x0E,
  kActRaiserActionObject_BottomExtent = 0x10,
  kActRaiserActionObject_Handler = 0x12,
  kActRaiserActionObject_AnimationAddress = 0x16,
  /* BYTE. +$16..+$18 is one 24-bit pointer (addr16 + bank8); the byte at +$19
   * is the record's base OAM attribute, not the pointer's high half. Read this
   * field 8-bit — a 16-bit read silently returns bank | attributes<<8. */
  kActRaiserActionObject_AnimationBank = 0x18,
  kActRaiserActionObject_BaseAttributes = 0x19,   /* byte; mirrors +$29 */
  kActRaiserActionObject_AnimationState = 0x1A,
  kActRaiserActionObject_AnimationIndex = 0x1C,
  /* Polymorphic control-flow/source fields. They are only stable identities
   * within a measured actor family; presentation observers must combine them
   * with animation state/visual/composition instead of treating them as a
   * universal object type. */
  kActRaiserActionObject_ResumeAddress = 0x1E,
  kActRaiserActionObject_Composition = 0x20,
  kActRaiserActionObject_Visual = 0x22,
  kActRaiserActionObject_Wait = 0x24,
  kActRaiserActionObject_FlipAttributes = 0x28,
  /* Contact damage dealt to the player and hit points, copied from spawn
   * record bytes +7/+8 by $00:95F0; $8538 children start with zero HP. */
  kActRaiserActionObject_Attack = 0x2A,
  kActRaiserActionObject_HitPoints = 0x2C,
  kActRaiserActionObject_Flags = 0x30,
  kActRaiserActionObject_SourceDescriptor = 0x32,
  kActRaiserActionObject_LocalCounter = 0x38,
  kActRaiserActionObject_SpawnerBacklink = 0x3A,
} ActRaiserActionObjectField;

/* Low-WRAM (bank $7E, addresses $0000-$FFFF) 16-bit access.
 *
 * The uint16 parameter is deliberate and load-bearing: passing a bank-$7F
 * semantic constant here is a TRUNCATION BUG, and the narrow type is what makes
 * the compiler say so. It has caught one real instance -- the sim map picker flag
 * at $7F:9215 (constant 0x19215) was read through this helper and silently became
 * 0x9215, so the picker never activated; -Wall reported "changes value from 102933
 * to 37397" and it went unnoticed among the pre-existing warnings in that file.
 *
 * If the address you have is >= 0x10000, you want ActRaiser_ReadWramMirror16
 * below. Do NOT widen this parameter to make a call compile. */
static inline uint16 ActRaiser_ReadWram16(uint16 address) {
  return (uint16)(g_ram[address] |
                  (g_ram[(uint16)(address + 1)] << 8));
}

static inline void ActRaiser_WriteWram16(uint16 address, uint16 value) {
  g_ram[address] = (uint8)value;
  g_ram[(uint16)(address + 1)] = (uint8)(value >> 8);
}

/* Full 128-KiB $7E/$7F mirror access. Keep this distinct from the established
 * low-WRAM helper so a bank-$7F semantic address cannot silently truncate to
 * 16 bits at the call boundary. */
static inline uint16 ActRaiser_ReadWramMirror16(uint32 address) {
  return (uint16)(g_ram[address] | (g_ram[address + 1] << 8));
}

static inline void ActRaiser_WriteWramMirror16(uint32 address, uint16 value) {
  g_ram[address] = (uint8)value;
  g_ram[address + 1] = (uint8)(value >> 8);
}

static inline int ActRaiser_IsActionMapGroup(uint8 map_group) {
  return map_group >= kActRaiserActionMapGroup_First &&
         map_group <= kActRaiserActionMapGroup_Last;
}

/* Last valid $19 for each action group. Keep the room-domain contract beside
 * the group-domain contract: host catalogues (Diorama ROM backdrops), action
 * BG policy, and developer tools must not grow independent copies that accept
 * different rooms. */
static inline uint8 ActRaiser_ActionMapLast(uint8 map_group) {
  static const uint8 kLastMap[] = {
    0, 4, 8, 6, 7, 8, 8, 8,
  };
  return ActRaiser_IsActionMapGroup(map_group)
      ? kLastMap[map_group] : 0;
}

static inline int ActRaiser_IsActionMap(uint8 map_group, uint8 map_number) {
  const uint8 last = ActRaiser_ActionMapLast(map_group);
  return map_number > 0 && map_number <= last;
}

/* The camera is the origin of the native view. Limit each extra band to
 * the world remaining on that side, including during map transitions. */
static inline void ActRaiser_TownAxisMargins(int camera, int maximum, int requested,
                                            int *before, int *after) {
  if (camera < 0) camera = 0;
  if (camera > maximum) camera = maximum;
  if (requested < 0) requested = 0;
  *before = camera < requested ? camera : requested;
  *after = maximum - camera < requested ? maximum - camera : requested;
}

/* Real OAM covers the classic view. Projected towns can request additional
 * host-only parts without spending native OAM slots. */
typedef struct ActRaiserSimSpriteRangePolicy {
  int real_oam_horizontal;
  int real_oam_vertical;
  int extended_horizontal;
  int extended_vertical;
  int lifetime_horizontal;
  int lifetime_vertical;
} ActRaiserSimSpriteRangePolicy;

/* Classic arrows must reach the visible edges when the camera stops
 * short of the native limits. In 3D the player range independently sets
 * projectile lifetime on both axes, regardless of the capture width.
 * Keeping this outside the live emitter makes 4:3/Wide Raw behavior unit
 * testable instead of depending on a ROM replay to catch preset coupling. */
static inline ActRaiserSimSpriteRangePolicy
ActRaiser_ResolveSimSpriteRangePolicy(bool sim3d_enabled, int view_range,
                                     bool wide_real_oam_enabled,
                                     int widescreen_extra, int extra_rows) {
  if (view_range < 0) view_range = 0;
  if (widescreen_extra < 0) widescreen_extra = 0;
  int real_oam = wide_real_oam_enabled ? widescreen_extra : 0;
  const int real_rows = wide_real_oam_enabled && !sim3d_enabled && extra_rows > 0
      ? extra_rows : 0;
  int gameplay_range = sim3d_enabled ? view_range : 0;
  return (ActRaiserSimSpriteRangePolicy){
    .real_oam_horizontal = real_oam,
    .real_oam_vertical = real_rows,
    .extended_horizontal = gameplay_range > real_oam
        ? gameplay_range : real_oam,
    .extended_vertical = sim3d_enabled ? gameplay_range : real_rows,
    .lifetime_horizontal = sim3d_enabled ? gameplay_range : real_oam,
    .lifetime_vertical = sim3d_enabled ? gameplay_range : real_rows,
  };
}

void ActRaiser_SimSpriteMargins(int *left, int *right,
                                int *top, int *bottom);
typedef enum ActRaiserExactPositionOwner {
  kActRaiserExactPositionOwner_None = 0,
  kActRaiserExactPositionOwner_Action,
  kActRaiserExactPositionOwner_Sim,
} ActRaiserExactPositionOwner;
/* Exact-position state is persistent across paused redraws, so ownership is
 * explicit rather than inferred from a one-shot frame latch. Each emitter
 * marks the sideband immediately after clearing it; scene validation clears a
 * mismatched owner before scanout. */
void ActRaiser_MarkExactPositionOwner(ActRaiserExactPositionOwner owner);
ActRaiserExactPositionOwner ActRaiser_GetExactPositionOwner(void);

static inline int ActRaiser_IsSimulationTown(uint8 map_group,
                                             uint8 map_number) {
  return map_group == kActRaiserMapGroup_NonAction &&
         map_number >= kActRaiserSimulationTown_First &&
         map_number <= kActRaiserSimulationTown_Last;
}

/* Keep the pure form available to the capture and feature-mask tests. The ROM
 * uses the full word at $7F:9215, so any nonzero value means the authentic
 * top-down position-picker view is required. */
static inline int ActRaiser_SimMapPickerActiveForState(uint8 map_group,
                                                       uint8 map_number,
                                                       uint16 picker_flag) {
  return ActRaiser_IsSimulationTown(map_group, map_number) &&
         picker_flag != 0;
}

static inline int ActRaiser_SimMapPickerActive(void) {
  return ActRaiser_SimMapPickerActiveForState(
      g_ram[kActRaiserWram_MapGroup],
      g_ram[kActRaiserWram_CurrentMap],
      ActRaiser_ReadWramMirror16(kActRaiserWram_SimMapPickerFlag));
}

#endif  /* AR_ACTRAISER_GAME_H */
