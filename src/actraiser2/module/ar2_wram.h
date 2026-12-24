#ifndef AR_AR2_WRAM_H
#define AR_AR2_WRAM_H

#include "snesrecomp/game/runtime_constants.h"

/* Native ActRaiser 2 WRAM offsets shared by the stage loader and capture code. */
enum {
  kAr2Wram_MoveBlock = 0x0502,
  kAr2Wram_Stage = 0x0518,
  kAr2Wram_Scene = 0x051A,
  kAr2Wram_ApuCommand = 0x05F5,
};

#endif
