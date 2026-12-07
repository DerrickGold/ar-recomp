/* Optional presentation hooks for the stock profile. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "action/action_bg_tuner.h"
#include "action/action_effect_clock.h"
#include "action/action_trunk.h"
#include "action/action_voxel.h"
#include "actraiser/actraiser_church_capture.h"
#include "actraiser/actraiser_death_heim_hub.h"
#include "actraiser/actraiser_rtl.h"
#include "actraiser/enhancements/actraiser_camera_internal.h"
#include "actraiser/enhancements/actraiser_enhancements_internal.h"
#include "sim/sim3d/sim3d.h"

void ActRaiserChurchCapture_BeginFrame(void) {}
void ActRaiserChurchCapture_Complete(SrResult status, const SrPpuScanoutResult *result) {}
void ActRaiserChurchCapture_Prepare(const SnesRunnerApi *api, SrRunnerHandle *runner, const SrPpuFrameTransactionContext *frame, const ActRaiserSpriteOwnership *ownership) {}
void ActRaiser_DioramaApronFinish(const ActionApronGeometry *geom) {}
uint8_t ActRaiser_DioramaBgApronMask(void) { uint8_t r; memset(&r, 0, sizeof r); return r; }
bool ActRaiser_DioramaBoundsTrackingActive(void) { bool r; memset(&r, 0, sizeof r); return r; }
void ActRaiser_DioramaDeathHeimEyesPrepare(void) {}
bool ActRaiser_DioramaDeathHeimHubFacesPromoted(void) { bool r; memset(&r, 0, sizeof r); return r; }
void ActRaiser_DioramaDeathHeimHubStatuesFinish(int width) {}
bool ActRaiser_DioramaNeedsBgApron(const DioramaRoomOverride *room, unsigned bg, bool pixel_edits, bool world_available) { bool r; memset(&r, 0, sizeof r); return r; }
void ActRaiser_DioramaSampleBg2Bounds(const SrPpuStateSnapshot *ppu, int screen_y) {}
void ActRaiser_HudIconBeginFrame(void) {}
void ActRaiser_HudIconComplete(SrResult status, const SrPpuScanoutResult *result) {}
void ActRaiser_HudIconPrepare(void) {}
void ActRaiser_PrepareDioramaCapture(const SrPpuStateSnapshot *ppu) {}
void ActRaiser_PrepareSceneMasks(uint8_t map_group, uint8_t map_number) {}
SrPpuBackgroundViewRequest ActRaiser_PrepareSkyboxView(const SrPpuFrameTransactionContext *context, const SnesRunnerApi *scanout_api, bool scanout_ready, bool profile_diorama, float *world_x_fraction) { SrPpuBackgroundViewRequest r; memset(&r, 0, sizeof r); return r; }
void ActRaiser_PrepareTownCapture(void) {}
unsigned ActRaiser_PrepareTrunkGuard(const SnesRunnerApi *api, bool scanout_ready, bool profile_diorama, SrPpuBackgroundGuardRequest guards[2], DioramaTrunkGuardSource *source) { unsigned r; memset(&r, 0, sizeof r); return r; }
unsigned ActRaiser_PrepareVoxelGuard(const SnesRunnerApi *api, bool scanout_ready, bool profile_diorama, SrPpuBackgroundGuardRequest *guard, SrPpuBackgroundGuardBands *bands, DioramaVoxelGuardSource *source) { unsigned r; memset(&r, 0, sizeof r); return r; }
bool ActionBgTuner_ApplyDraft(ActionBgPlan *plan) { bool r; memset(&r, 0, sizeof r); return r; }
void ActionBgTuner_BeginFrame(void) {}
bool ActionBgTuner_ObservePlan(uint8_t map_group, uint8_t map_number, const ActionBgPlan *canonical, ActionBgTunerLimits limits) { bool r; memset(&r, 0, sizeof r); return r; }
void ActionEffectGameplayClock_CompletePass(void) {}
bool ActionTrunk_Build(ActionTrunkAssets *, const ActionRoomScene *, const struct DioramaRoomOverride *) { bool r; memset(&r, 0, sizeof r); return r; }
bool ActionVoxel_Active(const ActionVoxelGeometry *c, unsigned group, unsigned room) { bool r; memset(&r, 0, sizeof r); return r; }
bool ActionVoxel_AnimationIsPresentationOnly(const ActionRoomScene *scene, const ActionRoomScene *reference, const DioramaRoomOverride *terrain, const uint16_t *tiles, size_t tile_pitch) { bool r; memset(&r, 0, sizeof r); return r; }
bool ActionVoxel_AnimationMatches(const ActionRoomScene *reference, const uint8_t characters[kActionRoomSceneCharacterBytes], size_t *offset, size_t *bytes) { bool r; memset(&r, 0, sizeof r); return r; }
bool ActionVoxel_BuildWithTiles(ActionVoxelGeometry *c, const ActionRoomScene *scene, const DioramaRoomOverride *terrain, ActionVoxelSettings settings, const uint16_t *tiles, size_t tile_pitch) { bool r; memset(&r, 0, sizeof r); return r; }
bool ActionVoxel_CellOwnsArtwork(const DioramaVoxelCell *) { bool r; memset(&r, 0, sizeof r); return r; }
ActionVoxelGeometry *ActionVoxel_Create(void) { ActionVoxelGeometry * r; memset(&r, 0, sizeof r); return r; }
bool ActionVoxel_HasCutouts(const ActionVoxelGeometry *c) { bool r; memset(&r, 0, sizeof r); return r; }
ActionVoxelProfile ActionVoxel_Profile(const ActionVoxelGeometry *geometry) { ActionVoxelProfile r; memset(&r, 0, sizeof r); return r; }
ActionVoxelProfile ActionVoxel_ProfileForRoom(unsigned group, unsigned room) { ActionVoxelProfile r; memset(&r, 0, sizeof r); return r; }
uint16_t *ActionVoxel_RecordOwners(const DioramaVoxelEdits *,int x16,int y16,int width16,int height16) { uint16_t * r; memset(&r, 0, sizeof r); return r; }
void ActionVoxel_Release(const ActionVoxelGeometry *geometry) {}
const ActionVoxelGeometry *ActionVoxel_Retain(const ActionVoxelGeometry *geometry) { const ActionVoxelGeometry * r; memset(&r, 0, sizeof r); return r; }
uint64_t ActionVoxel_Revision(const ActionVoxelGeometry *geometry) { uint64_t r; memset(&r, 0, sizeof r); return r; }
ActionVoxelSettings ActionVoxel_SettingsForRoom(unsigned group, unsigned room) { ActionVoxelSettings r; memset(&r, 0, sizeof r); return r; }
bool ActionVoxel_ValidBounds(int x0, int y0, int x1, int y1) { bool r; memset(&r, 0, sizeof r); return r; }
bool Sim3D_BeginFrame(void) { bool r; memset(&r, 0, sizeof r); return r; }
void Sim3D_FinishCapture(uint8_t *authentic_pixels, int authentic_pitch, uint16_t game_frame) {}
Sim3DCaptureContractFailure Sim3D_GetCaptureContractFailure(void) { Sim3DCaptureContractFailure r; memset(&r, 0, sizeof r); return r; }
