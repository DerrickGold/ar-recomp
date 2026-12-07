// Game coroutine stacks (snesds.h): a recompiled main loop never returns, so a game runs it
// on its own stack and switches back to the host at each vblank wait.
#include <stdint.h>
#include <string.h>

#include "snesds.h"

void ArCoroutine_Entry(void);  // coroutine.S

// The ARMv5 frame SnesDs_CoroutineSwitch pops on the first resume: r3-r11, lr, with the entry
// function in r5 and ArCoroutine_Entry as the return address.
void *SnesDs_CoroutinePrepare(void *stack, size_t size, void (*entry)(void))
{
    uintptr_t top = ((uintptr_t)stack + size) & ~(uintptr_t)7;
    void **frame = (void **)(top - 40);
    memset(frame, 0, 40);
    frame[2] = (void *)entry;              // r5
    frame[9] = (void *)ArCoroutine_Entry;  // lr
    return frame;
}
