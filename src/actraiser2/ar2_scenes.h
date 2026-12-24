#ifndef AR_AR2_SCENES_H
#define AR_AR2_SCENES_H

/* Scene and entrance lookup for the ActRaiser 2 globe and game module. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct Ar2SceneProfile {
  uint8_t scene, entrance;
} Ar2SceneProfile;

/* Shared by the globe and private module; neither needs the other's runtime. */
static inline const Ar2SceneProfile *Ar2Scenes_Find(unsigned scene) {
  static const Ar2SceneProfile profiles[] = {
#define AR2_SCENE(scene, entrance) {scene, entrance},
#include "ar2_scenes.inc"
#undef AR2_SCENE
  };
  for (size_t i = 0; i < sizeof(profiles) / sizeof(*profiles); ++i)
    if (profiles[i].scene == scene) return &profiles[i];
  return NULL;
}

static inline bool Ar2Scenes_IsEntrance(unsigned scene) {
  const Ar2SceneProfile *profile = Ar2Scenes_Find(scene);
  return profile && profile->entrance == scene;
}
#endif
