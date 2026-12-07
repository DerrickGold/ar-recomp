#include <string.h>
#include "action/action_voxel.h"
#include "diorama/diorama_layer_order.h"
#include "diorama/diorama_performance.h"
#include "replacements/instrument_replacements.h"

const ActionVoxelGeometry *ActionVoxelAnimationCache_Acquire( const ActionVoxelAnimationCache *cache, int slot) { const ActionVoxelGeometry * r; memset(&r, 0, sizeof r); return r; }
void ActionVoxelAnimationCache_Clear(ActionVoxelAnimationCache *cache) {}
int ActionVoxelAnimationCache_Select(ActionVoxelAnimationCache *cache, int phase, const ActionVoxelBuildSource *source, const ActionRoomScene *reference) { int r; memset(&r, 0, sizeof r); return r; }
bool ActionVoxelAnimationCache_SharesPhases(const ActionVoxelAnimationCache *cache) { bool r; memset(&r, 0, sizeof r); return r; }
void ActionVoxelAnimationCache_Store(ActionVoxelAnimationCache *cache, int slot, const ActionVoxelGeometry *geometry) {}
void ActionVoxelAuthoredLayout_Clear(ActionVoxelAuthoredLayout **layout) {}
bool ActionVoxel_BuildFromSource(ActionVoxelGeometry *c, const ActionVoxelBuildSource *source, ActionVoxelSettings settings) { bool r; memset(&r, 0, sizeof r); return r; }
bool ActionVoxel_BuildInputsEqual(const ActionVoxelBuildSource *a, const ActionVoxelBuildSource *b) { bool r; memset(&r, 0, sizeof r); return r; }
bool ActionVoxel_CollectCharacterSources(const ActionVoxelBuildSource *source, ActionVoxelCharacterSources *sources) { bool r; memset(&r, 0, sizeof r); return r; }
bool ActionVoxel_DescribeAnimation(const ActionRoomScene *reference, ActionVoxelAnimation *animation) { bool r; memset(&r, 0, sizeof r); return r; }
int ActionVoxel_MatchAnimationPhase(const ActionRoomScene *reference, const ActionVoxelAnimation *animation, const uint8_t *uploaded) { int r; memset(&r, 0, sizeof r); return r; }
bool ActionVoxel_UsesAnimatedCharacters(const ActionVoxelCharacterSources *sources, const ActionVoxelAnimation *animation) { bool r; memset(&r, 0, sizeof r); return r; }
bool DioramaLayerOrder_VoxelGeometryInputsEqual(const DioramaRoomOverride *a, const DioramaRoomOverride *b, bool include_bg2) { bool r; memset(&r, 0, sizeof r); return r; }
uint64_t DioramaLayerOrder_VoxelGeometryKey(const DioramaRoomOverride *room, bool include_bg2) { uint64_t r; memset(&r, 0, sizeof r); return r; }
bool DioramaPerformance_LoggingEnabled(void) { bool r; memset(&r, 0, sizeof r); return r; }
void InstrumentReplacements_BindRunner(SrRunnerHandle *runner) {}
