#ifndef AR_PLATFORM_COROUTINE_H
#define AR_PLATFORM_COROUTINE_H

#include <stddef.h>
#include "ards_shared.h"

void *SnesDs_CoroutinePrepare(void *stack, size_t size, void (*entry)(void));
void ArCoroutine_Switch(void **save_sp, void *load_sp);

static inline void *ArPlatformCoroutine_Prepare(void (*entry)(void)) {
  return SnesDs_CoroutinePrepare((void *)ARDS_STOCK_GAME_STACK_ADDR,
                                 ARDS_STOCK_GAME_STACK_SIZE, entry);
}

#endif
