#ifndef AR_AARCH64_COROUTINE_H
#define AR_AARCH64_COROUTINE_H
/* Stack switching for AArch64 where ucontext is unavailable: bionic declares
 * ucontext_t but implements none of getcontext/makecontext/swapcontext.
 *
 * This header defines the switch routine itself (hidden, so it stays private
 * to the binary that includes it). Include it from exactly one translation
 * unit per binary: the game includes it from actraiser_rtl.c and the
 * ActRaiser 2 module from ar2_coroutine.c.
 *
 * A suspended side's callee-saved registers (AAPCS64: x19-x30 and d8-d15)
 * sit in a 160-byte frame at its saved stack pointer. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

void ArCoroutine_Switch(void **save_sp, void *load_sp);
void ArCoroutine_Entry(void);
__asm__(
    ".text\n"
    ".p2align 2\n"
#ifdef __APPLE__
    ".private_extern _ArCoroutine_Switch\n"
    "_ArCoroutine_Switch:\n"
#else
    ".global ArCoroutine_Switch\n"
    ".hidden ArCoroutine_Switch\n"
    ".type ArCoroutine_Switch, %function\n"
    "ArCoroutine_Switch:\n"
#endif
    "  sub sp, sp, #160\n"
    "  stp x19, x20, [sp, #0]\n"
    "  stp x21, x22, [sp, #16]\n"
    "  stp x23, x24, [sp, #32]\n"
    "  stp x25, x26, [sp, #48]\n"
    "  stp x27, x28, [sp, #64]\n"
    "  stp x29, x30, [sp, #80]\n"
    "  stp d8, d9, [sp, #96]\n"
    "  stp d10, d11, [sp, #112]\n"
    "  stp d12, d13, [sp, #128]\n"
    "  stp d14, d15, [sp, #144]\n"
    "  mov x9, sp\n"
    "  str x9, [x0]\n"
    "  mov sp, x1\n"
    "  ldp x19, x20, [sp, #0]\n"
    "  ldp x21, x22, [sp, #16]\n"
    "  ldp x23, x24, [sp, #32]\n"
    "  ldp x25, x26, [sp, #48]\n"
    "  ldp x27, x28, [sp, #64]\n"
    "  ldp x29, x30, [sp, #80]\n"
    "  ldp d8, d9, [sp, #96]\n"
    "  ldp d10, d11, [sp, #112]\n"
    "  ldp d12, d13, [sp, #128]\n"
    "  ldp d14, d15, [sp, #144]\n"
    "  add sp, sp, #160\n"
    "  ret\n"
#ifdef __APPLE__
    ".private_extern _ArCoroutine_Entry\n"
    "_ArCoroutine_Entry:\n"
#else
    ".size ArCoroutine_Switch, .-ArCoroutine_Switch\n"
    /* First resume of a fresh stack "returns" here with the entry function
     * in x20. A coroutine entry never returns; trap if it ever does. */
    ".global ArCoroutine_Entry\n"
    ".hidden ArCoroutine_Entry\n"
    ".type ArCoroutine_Entry, %function\n"
    "ArCoroutine_Entry:\n"
#endif
    "  blr x20\n"
    "  brk #0\n"
#ifndef __APPLE__
    ".size ArCoroutine_Entry, .-ArCoroutine_Entry\n"
#endif
);

/* Builds the frame ArCoroutine_Switch pops on the first resume of STACK and
 * returns the stack pointer to resume. */
static inline void *ArCoroutine_PrepareStack(void *stack, size_t size, void (*entry)(void)) {
  uintptr_t top = ((uintptr_t)stack + size) & ~(uintptr_t)15;
  void **frame = (void **)(top - 160);
  memset(frame, 0, 160);
  frame[1] = (void *)entry;              /* x20 */
  frame[11] = (void *)ArCoroutine_Entry; /* x30 */
  return frame;
}
#endif
