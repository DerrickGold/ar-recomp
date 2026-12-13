#ifndef AR_PLATFORM_COROUTINE_H
#define AR_PLATFORM_COROUTINE_H

#include "snesds.h"
#include "snesds_shared.h"

#define ArCoroutine_Switch SnesDs_CoroutineSwitch

static inline void *ArPlatformCoroutine_Prepare(void (*entry)(void)) {
  return SnesDs_CoroutinePrepare((void *)SNESDS_STOCK_GAME_STACK_ADDR,
                                 SNESDS_STOCK_GAME_STACK_SIZE, entry);
}

#endif
