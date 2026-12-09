#ifndef SNESRECOMP_GAME_GENERATED_SUPPORT_H
#define SNESRECOMP_GAME_GENERATED_SUPPORT_H

#include "snesrecomp/game/compiled_entry.h"
#include "snesrecomp/game/runtime_constants.h"
#include "snesrecomp/game/types.h"

#ifdef __cplusplus
extern "C" {
#endif

uint8 *SnesRomPtr(uint32 address);
void SnesEnterNativeMode(void);
uint8 *IndirPtrDB(uint8 direct_page_address, uint16 offset);

#ifndef SNESRECOMP_WATCHDOG
#define SNESRECOMP_WATCHDOG 0
#endif

extern uint64_t g_watchdog_loop_headers;
extern const char *g_last_recomp_func;
extern const char *g_recomp_stack[];
extern unsigned long g_recomp_push_count;
extern int g_watchdog_tripped;
#if !SNESRECOMP_WATCHDOG && !SNESRECOMP_COUNT_WATCHDOG_HEADERS
extern inline __attribute__((gnu_inline, always_inline))
void WatchdogCheck(void) {}  /* inline-only: no symbol, fits funcs.h's decl */
#else
void WatchdogCheck(void);
#endif
void WatchdogFrameStart(void);
void WatchdogFrameEnd(void);
#if SNESRECOMP_WATCHDOG
extern void (*g_watchdog_yield_hook)(void);
#endif
extern int g_recomp_stack_top;
#if SNESRECOMP_MINIMAL_ACTIVATION_STACK && SNESRECOMP_COMPACT_SHIPPING
/* A compact shipping build has no names to keep: every generated entry is
 * unnamed. Keep the depth, which return and transfer ownership are indexed
 * by, and nothing else. A pop is inline at every exit of every generated
 * function, so this is most of what an activation costs in code. */
static inline void RecompStackPush(const char *name) {
    (void)name;
    if (g_recomp_stack_top < kRuntimeRecompStackCapacity) ++g_recomp_stack_top;
}
static inline void RecompStackPop(void) {
    if (g_recomp_stack_top > 0) --g_recomp_stack_top;
}
#elif SNESRECOMP_MINIMAL_ACTIVATION_STACK
/* Keep game-visible call names while omitting boundary-audit records. */
static inline void RecompStackPush(const char *name) {
    if (name == NULL) name = "(unnamed)";
    ++g_recomp_push_count;
    if (g_recomp_stack_top < kRuntimeRecompStackCapacity)
        g_recomp_stack[g_recomp_stack_top++] = name;
    g_last_recomp_func = name;
}
static inline void RecompStackPop(void) {
    if (g_recomp_stack_top > 0) --g_recomp_stack_top;
    g_last_recomp_func = g_recomp_stack_top > 0
        ? g_recomp_stack[g_recomp_stack_top - 1] : "(none)";
}
#else
void RecompStackPush(const char *name);
void RecompStackPop(void);
#endif
void RecompStackDump(void);
extern uint16_t g_cpu_entry_s[];
extern uint8_t g_cpu_entry_hrv[];
int cpu_resolve_ancestor_skip(uint16_t return_stack);
/** Number of valid entries currently retained by the block-history ring.
 * This can exceed the count copied by sr_block_history when the caller's
 * output buffer is shorter than the retained history. */
int sr_block_history_available(void);
int sr_block_history(uint32 *output, int maximum);
extern uint32 g_sr_block_ring[kRuntimeBlockTraceRingCapacity];
extern uint32 g_sr_block_aux[kRuntimeBlockTraceRingCapacity];
extern uint16 g_sr_block_stack[kRuntimeBlockTraceRingCapacity];
extern unsigned g_sr_block_index;

extern uint32_t g_tailcall_pc24;
extern uint16_t g_tailcall_miss_s;
extern uint32_t g_tailcall_src24;
void cpu_tailcall_request(uint32_t pc24, uint16_t miss_stack,
                          uint32_t source_pc24);
void cpu_tailcall_inherit_return_context(uint16_t entry_stack, uint8_t hrv);
int cpu_take_tailcall_return_context(uint16_t *entry_stack, uint8_t *hrv);
struct CpuState;
/** Generated entry envelope only. Consumes inherited return ownership and
 * restores the separately captured live PB/hint for a native continuation.
 * Legacy contexts retain their original ownership-as-live-hint behavior. */
int cpu_take_tailcall_entry_context(struct CpuState *cpu, uint16_t *entry_stack,
                                   uint8_t *inherited_hrv);

#ifdef __cplusplus
}
#endif

#endif
