#ifndef AR_VOXEL_PICK_H
#define AR_VOXEL_PICK_H

/* Voxel hit testing and selection hulls for the action editor. */

#include <stdbool.h>
#include "render/render_types.h"

struct DioramaVoxelPickFace;

typedef struct EditorVoxelPickHit {
  float world_x, world_y;
  float depth; /* Screen-linear NDC depth; smaller values are nearer. */
} EditorVoxelPickHit;

/* Uses the submitted quad's 0,1,2 / 0,2,3 triangulation. Native map coordinates
 * are perspective corrected, unlike NDC depth. Both windings are accepted.
 * A miss or malformed face leaves out_hit unchanged. */
bool EditorVoxelPick_Hit(const struct DioramaVoxelPickFace *face,
    float screen_x, float screen_y, EditorVoxelPickHit *out_hit);

/* Convex outline of finite projected points. Sorts points in place; out must
 * be separate storage with room for twice count points. Exact orientation
 * keeps support corners when segmented faces differ by one float ULP. */
unsigned EditorVoxelPick_Hull(ArRenderPointF *points,unsigned count,ArRenderPointF *out);

#endif /* AR_VOXEL_PICK_H */
