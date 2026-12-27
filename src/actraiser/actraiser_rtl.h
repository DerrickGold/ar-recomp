#ifndef AR_ACTRAISER_RTL_H
#define AR_ACTRAISER_RTL_H
/* ActRaiser runtime: binds the game to the runner: game initialization and
 * coroutine lifecycle, the runner handle, PPU frame drawing, snapshots, and
 * the capture views the presenters read.
 * Phase: game (one coroutine owner; main for synchronous runs, producer owns
 * every tick from startup). Runner access is serialized with that owner. */

#include "render/hud_icon_frame.h"
#include "action/action_obj_apron.h"
#include "action/action_bg_plan.h"
#include "diorama/diorama_trunk_guard.h"
#include "diorama/diorama_voxel_guard.h"
#include "diorama/diorama_terrain_source.h"
#include "snesrecomp/game.h"
#include "snesrecomp/game/cpu.h"
#include "snesrecomp/game/runtime.h"
#include "snesrecomp/game/snes_regs.h"

typedef struct SrRunnerHandle SrRunnerHandle;

/* The game description main() hands the runner; defined in
 * actraiser_cpu_infra.c. */
extern const RtlGameModule kActRaiserGameModule;

/* Lifecycle-owned runner binding. Game code retains only the opaque handle;
 * concrete console/component layouts remain runner-private. */
void ActRaiser_BindRunner(SrRunnerHandle *runner);
void ActRaiserDrawPpuFrame(void);

typedef struct ActRaiserRomSetupResult {
  bool visual_patches_applied;
  bool randomizer_initialized;
} ActRaiserRomSetupResult;

bool ActRaiser_InitializeGame(
    const RtlGameInitializeContext *context);
/* Result copied from the most recent lifecycle initialization callback. The
 * mutable ROM view itself is callback-scoped and is never retained. */
ActRaiserRomSetupResult ActRaiser_LastRomSetupResult(void);

/* The apron geometry in force this frame, or {ws_extra, 0} when the apron is
 * not live. `apron == 0` is the disable lever the whole phase rides on: every
 * apron-aware site collapses to its pre-apron expression, so callers test that
 * rather than re-deriving the policy. Live only under the diorama margin policy
 * (host_display.c pins g_ws_extra to the ActRaiser display cap there), because
 * flat mode
 * never samples the columns the apron would fill. */
ActionApronGeometry ActRaiser_ObjApronGeometry(void);

/* The widescreen margin geometry the most recent
 * frame was actually RENDERED with, latched at the end of ActRaiserDrawPpuFrame.
 * A consumer of that frame's captured pixels must use this rather than reading
 * g_ppu->extraLeftCur/extraRightCur, which can be zeroed between the draw and
 * the frame-slot capture (see the latch's comment). Any pointer may be NULL. */
void ActRaiser_LiveMargins(int *left, int *right);
/* The resolved per-layer/per-band background plan and capture-padding fact
 * belonging to those same pixels. Returns false only for an invalid plan. */
bool ActRaiser_LiveActionBgPlan(ActionBgPlan *out,
                                bool *pad_captured_to_budget);
/* Scene identity latched with the rendered pixels, before effect-local scopes. */
uint8_t ActRaiser_LiveScenerySection(void);
/* Optional host-owned skybox pixels from the same completed scanout. Borrowed
 * until the next tick/reset, like the other FrameSlot surface products.
 * world_x is the canonical left edge resolved from that scanout request. */
void ActRaiser_LiveDioramaSkybox(SrPpuSurfaceView *out, int32_t *world_x,
                               float *world_x_fraction, bool *periodic);
/* Complete native source strips belonging to the same selected frame. */
void ActRaiser_LiveDioramaTrunkGuard(DioramaTrunkGuardSource *out);
void ActRaiser_LiveDioramaVoxelGuard(DioramaVoxelGuardSource *out);
const DioramaTerrainSource *ActRaiser_LiveDioramaTerrain(void);
ArRenderRectI ActRaiser_LiveDioramaTerrainWorld(void);
void ActRaiser_ResetDioramaTerrain(void);
const SrPpuBgPacket *ActRaiser_LiveBackgroundPacket(void);
/* Scanout-owner only. A non-null target must live through frame consumption.
 * Reset before yielding ownership; this retains the last publication for
 * paused/diagnostic recapture before borrowed storage can be released. */
void ActRaiser_SetBackgroundPacketTarget(SrPpuBgPacket *packet);
/* Vertical geometry latched with the last rendered frame. Either pointer may
 * be NULL. */
void ActRaiser_LiveVerticalMargins(int *top, int *bottom);
/* Primary scenery extent used to resolve those margins, including pasted
 * Diorama tiles. A zero height means the native plan supplies the extent. */
void ActRaiser_LiveDioramaVerticalExtent(int *world_y0, int *world_height);
/* Finite playfield scenery for horizontal presentation framing. A zero width
 * leaves native, repeating, fixed-extent and non-widescreen views unchanged. */
void ActRaiser_LiveDioramaHorizontalExtent(int *world_x0, int *world_width);
void ActRaiser_LiveDioramaFraming(int *x, int *y);
/* Finite BG2 source interval observed during the completed diorama scanout,
 * in authentic screen coordinates. False when no finite rows were observed. */
bool ActRaiser_DioramaBg2SourceBounds(int *x0, int *x1);
unsigned ActRaiser_TakeVextUnlockedObjects(void);

/* Completed transfer for the current frame, or an empty record. */
HudIconFrame ActRaiser_HudIconFrame(void);
/* True when the most recently rendered frame moved Death Heim 0701's face
 * band into its focal virtual plane after native capture. The PPU content mask
 * cannot observe host-side postprocessing, so FrameSlot uses this latch to
 * publish that plane. */
bool ActRaiser_DioramaDeathHeimHubFacesPromoted(void);
uint8_t ActRaiser_DioramaBgApronMask(void);
bool ActRaiser_DioramaReceiverAttributes(void);
bool ActRaiser_DioramaPropAttributes(void);
void ActRaiser_FullSnapshot(const char *prefix);
void RunOneFrameOfGame(void);
void ActRaiser_OnInidispWrite(uint8 value);
void ActRaiser_OnApuPortPace(uint8 port, uint8 value);
/* Game-thread authored glyph request. Uses the native event/audio routing and
 * dialogue-blip preference without changing CPU registers or execution history.
 * The original native glyph's suppression marker remains for its own COP. */
void ActRaiser_RequestDialogueBlip(CpuState *cpu);
/* Release the game coroutine's stack (guard-page mapping) / fiber at shutdown,
 * on its owning thread, before that thread exits. Safe when none was created. */
void ActRaiser_DestroyGameCoroutine(void);
/* Suspend only from the executing game coroutine. Host UI decisions use this
 * without issuing a native VBlank/input/timer update while their menu is open. */
void ActRaiser_YieldToHost(void);
/* Terminal credits self-loops: yield until the host resets the coroutine. */
RecompReturn ActRaiser_CreditsWaitForReset(CpuState *cpu);
/* Native vblank replacement: consumes the JSR return frame and yields. */
RecompReturn ActRaiser_WaitForVblank(CpuState *cpu);
int ActRaiser_ReadRdnmi(const RtlRdnmiReadContext *context);
bool ActRaiser_RecoverDispatchMiss(uint32 source_pc24, uint32 target_pc24);
void ActRaiser_SpcUploaderCompleteTick(void);
void ActRaiser_SpcUploadBindRunner(SrRunnerHandle *runner);
void ActRaiser_WidescreenSpritesBindRunner(SrRunnerHandle *runner);
bool ActRaiser_SpcUploadSource(CpuState *cpu, uint32 *source24);
bool ActRaiser_SpcUploadCustomize(CpuState *cpu,
                                  const SrSpcUploadContext *upload,
                                  uint32 source24);
void ActRaiser_SpcUploadCommit(SrSpcUploadContext *upload);
int ActRaiser_SpcUploadStackPop(const CpuState *cpu);

/* Temporary equipment belongs to one native update. Do not carry it into
 * snapshots, a different stage or the next frame after a live toggle. */
typedef struct ActRaiserCheatFrame {
  uint8 original_mp, granted_mp;
  bool granted_sword;
} ActRaiserCheatFrame;
ActRaiserCheatFrame ActRaiser_ApplyCheats(void);
void ActRaiser_FinishCheats(ActRaiserCheatFrame frame);
/* Debug aid: queue one action-stage spell-cycle step. Called from the host
 * input path; the request is consumed at the next frame boundary inside
 * ActRaiser_ApplyCheats, which is where WRAM and VRAM are quiet. Requests do
 * not stack — a burst of presses advances the selection once per frame at
 * most, and the request is dropped entirely if the cheat is disarmed, the
 * player is not in an action stage, or a cast is still resolving. */
void ActRaiser_RequestMagicCycle(void);
/* 0 when no spell is selected, else 1..4 ($02AC). Published into the frame
 * slot so the presentation layer can name the armed cheat's current spell
 * without presentation reading live WRAM. */
uint8 ActRaiser_SelectedMagic(void);
/* Stage the native level transition from a host debug action between ticks. */
void ActRaiser_Warp(unsigned region, unsigned map);
void ActRaiser_PrepareUpcomingVoxelRoom(uint8 group, uint8 room);
bool ActRaiser_PrepareCurrentVoxelRoom(void);

/* BG-only widescreen presentation helpers. The Sky Palace pair temporarily
 * decodes a box-free source map into only BG2's margin columns, then restores
 * game VRAM. Action world margins use the bounded HLE provider. */
void ActRaiser_WidescreenSkyPalacePrepare(SrRunnerHandle *runner);
void ActRaiser_WidescreenSkyPalaceRestore(SrRunnerHandle *runner);
void ActRaiser_WidescreenSpriteActivationProbe(void);

#endif  // AR_ACTRAISER_RTL_H
