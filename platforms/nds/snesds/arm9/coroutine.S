@ Game coroutine stack switch for the ARM946E-S (ARMv5TE, no FPU).
@ Saves r3-r11 and lr (r3 keeps the frame 8-byte aligned); matches
@ the initial frame the game's coroutine setup (PrepareCoroutineStack) lays out.
    .syntax unified
    .arm
    .text
    .p2align 2

    .global ArCoroutine_Switch
    .global SnesDs_CoroutineSwitch
    .type ArCoroutine_Switch, %function
    .type SnesDs_CoroutineSwitch, %function
@ void SnesDs_CoroutineSwitch(void **save_sp, void *load_sp) (snesds.h); ArCoroutine_Switch is
@ the same function under the name the first port used.
SnesDs_CoroutineSwitch:
ArCoroutine_Switch:
    push    {r3-r11, lr}
    str     sp, [r0]
    mov     sp, r1
    pop     {r3-r11, lr}
    bx      lr
    .size ArCoroutine_Switch, .-ArCoroutine_Switch

    .global ArCoroutine_Entry
    .type ArCoroutine_Entry, %function
@ First resume of a fresh stack lands here with the entry function in r5.
ArCoroutine_Entry:
    blx     r5
    udf     #0
    .size ArCoroutine_Entry, .-ArCoroutine_Entry

@ void ArdsCacheRegion3(void): make MPU region 3 (libnds's 0x08000000-0x0FFFFFFF GBA-slot
@ region, which holds this program in the 32 MB layout) data- and instruction-cacheable and
@ write-buffered. libnds leaves it uncached. Main RAM is already cached by libnds, so its DMA
@ users already flush; nothing else changes.
    .global ArdsCacheRegion3
    .type ArdsCacheRegion3, %function
    .arm
ArdsCacheRegion3:
    mrc p15, 0, r0, c2, c0, 0
    orr r0, r0, #8
    mcr p15, 0, r0, c2, c0, 0      @ data cacheable
    mrc p15, 0, r0, c2, c0, 1
    orr r0, r0, #8
    mcr p15, 0, r0, c2, c0, 1      @ instruction cacheable
    mrc p15, 0, r0, c3, c0, 0
    orr r0, r0, #8
    mcr p15, 0, r0, c3, c0, 0      @ write buffer
    bx lr
