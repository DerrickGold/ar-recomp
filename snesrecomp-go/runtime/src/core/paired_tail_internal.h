#ifndef SNESRECOMP_PAIRED_TAIL_INTERNAL_H
#define SNESRECOMP_PAIRED_TAIL_INTERNAL_H

#include "snesrecomp/game/cpu.h"

/* Opaque, transient execution tracking; not part of a saved machine state. */
typedef struct PairedTailDriver PairedTailDriver;
/* Captured ownership and live transport are independent. This value is
 * transient, borrowed execution state; it is never part of a CPU save. */
typedef RecompReturn (*SrNativeContinuationLeaf)(CpuState *cpu);
typedef struct SrTailcallEntryContext {
    uint16 entry_stack;
    uint8 inherited_hrv;
    uint8 live_hrv;
    uint8 live_pb;
    bool preserve_live_transport;
    bool transport_applied;
    /* Complete the physical leaf before any caller/driver adoption. */
    bool physical_footer;
    /* First-body override. Registry results also carry the M/X used to select them. */
    uint32 native_leaf_pc;
    SrNativeContinuationLeaf native_leaf;
} SrTailcallEntryContext;
extern PairedTailDriver *g_sr_paired_tail_driver;
/* Owner token while an adopted transfer unwinds through dead inner drivers.
 * Dispatch loops propagate the pending request; only this driver consumes it.
 * Cleared together with the other transient execution state on abandonment. */
extern PairedTailDriver *g_sr_paired_tail_owner;
/* Only the generated wrapper that issued an HLE branch may drive it locally.
 * An escaped child's tail must retain its nonlocal-return meaning. Also hands
 * back the serial the request's own install took (request_serial may be NULL). */
int sr_take_hle_tail_request(int activation_depth, SrTailcallEntryContext *context,
                             uint64 *request_serial);
void sr_inherit_native_continuation_context(uint16 entry_stack, uint8 inherited_hrv,
                                           uint8 live_hrv, uint8 live_pb);
void sr_inherit_physical_footer_context(uint16 entry_stack, uint8 inherited_hrv,
                                       uint8 live_hrv, uint8 live_pb);
/* Rewrite an HLE request's install for its paired driver or physical footer
 * without minting a new serial, but only while the slot still holds the
 * request_serial that install took; otherwise install afresh. The request path
 * never snapshots that serial, so one logical transfer keeps one token, as the
 * generated paired tail does (and the native RTS, which installs none). */
void sr_reinstall_hle_tail_context(uint64 request_serial, uint16 entry_stack,
        uint8 inherited_hrv, bool preserve_live_transport, bool physical_footer,
        uint8 live_hrv, uint8 live_pb);
/* Registry selection uses the authored continuation address. Its entry probes
 * and body retain the live bank/hint that the unsplit body would have seen.
 * Applying transport does not consume inherited ownership metadata. */
void sr_apply_native_continuation_transport(CpuState *cpu);
/* Install/consume only the first exact authored target. An unrelated or mirrored
 * first target clears the selector and retains ordinary registry lookup. */
void sr_set_native_continuation_leaf(uint32 pc24, SrNativeContinuationLeaf leaf);
SrNativeContinuationLeaf sr_take_native_continuation_leaf(uint32 pc24);
SrNativeContinuationLeaf sr_take_dispatch_leaf(CpuState *cpu, uint32 pc24);
SrNativeContinuationLeaf sr_lookup_indirect_dispatch(CpuState *cpu, uint32 pc24);
uint64 sr_tailcall_context_token(void);
void sr_discard_tailcall_context(uint64 token);
/* Dispatch one body, propagating its outward transfer before a prepared
 * parent unwinds. Uses the same registry/miss/PB/width logic as the driver. */
RecompReturn sr_dispatch_once_from(CpuState *cpu, uint32 pc24,
                                  uint16 miss_stack, uint32 source_pc24);

/* The one-shot context slot itself, and the bodies of its smallest operations.
 * A transfer between two generated functions installs a context, makes a
 * request, takes a token and has the dispatcher consult the slot twice, in
 * three source files; as calls those cost more than the transfer does. The
 * functions of the same purpose declared above and in generated_support.h are
 * these bodies, and remain the interface for everything outside the runtime's
 * own call, return and dispatch paths. */
extern SrTailcallEntryContext g_tailcall_context;
extern uint64 g_tailcall_context_serial;
extern uint64 g_tailcall_generated_serials;
extern bool g_tailcall_context_valid;
extern int g_hle_tail_request_depth;
extern uint32_t g_tailcall_pc24;
extern uint16_t g_tailcall_miss_s;
extern uint32_t g_tailcall_src24;

/* cpu_tailcall_inherit_return_context: ownership only, no live transport. */
static inline void sr_tail_inherit_return_context(uint16 entry_stack, uint8 hrv) {
    if (!++g_tailcall_generated_serials) ++g_tailcall_generated_serials;
    g_tailcall_context = (SrTailcallEntryContext){
        .entry_stack = entry_stack, .inherited_hrv = hrv, .live_hrv = hrv};
    g_tailcall_context_serial = g_tailcall_generated_serials;
    g_tailcall_context_valid = true;
}

/* cpu_tailcall_request */
static inline void sr_tail_request(uint32 pc24, uint16 miss_stack, uint32 source_pc24) {
    g_hle_tail_request_depth = 0;
    g_tailcall_pc24 = pc24 & 0xffffffu;
    g_tailcall_miss_s = miss_stack;
    g_tailcall_src24 = source_pc24 & 0xffffffu;
}

/* sr_tailcall_context_token */
static inline uint64 sr_tail_context_token(void) {
    return g_tailcall_context_valid ? g_tailcall_context_serial : 0;
}

/* sr_apply_native_continuation_transport, for a CPU known to exist. */
static inline void sr_tail_apply_transport(CpuState *cpu) {
    if (g_tailcall_context_valid && g_tailcall_context.preserve_live_transport &&
        !g_tailcall_context.transport_applied) {
        cpu->PB = g_tailcall_context.live_pb;
        cpu->host_return_valid = g_tailcall_context.live_hrv;
        g_tailcall_context.transport_applied = true;
    }
}

/* A native override is keyed only by its address. A resolved registry body
 * is valid for that address and those live widths, and can be discarded. */
enum { kResolvedLeafKey = 1u << 26 };
static inline uint32 sr_resolved_leaf_key(const CpuState *cpu, uint32 pc24) {
    return (pc24 & 0xffffffu) | kResolvedLeafKey |
           ((uint32)(cpu->m_flag & 1u) << 24) | ((uint32)(cpu->x_flag & 1u) << 25);
}

/* sr_take_native_continuation_leaf */
static inline SrNativeContinuationLeaf sr_tail_take_leaf(uint32 pc24) {
    if (!g_tailcall_context_valid || g_tailcall_context.native_leaf == NULL) return NULL;
    const SrNativeContinuationLeaf leaf =
        (pc24 & 0xffffffu) == g_tailcall_context.native_leaf_pc
            ? g_tailcall_context.native_leaf : NULL;
    /* Taking the first dispatch clears only selection. The real prologue still
     * consumes independent ownership and retains entry-observer live edits. */
    g_tailcall_context.native_leaf = NULL;
    g_tailcall_context.native_leaf_pc = 0;
    return leaf;
}

/* cpu_take_tailcall_return_context with nothing to hand back: drop the slot. */
static inline void sr_tail_drop_context(void) {
    if (!g_tailcall_context_valid) return;
    g_tailcall_context_valid = false;
    g_hle_tail_request_depth = 0;
}

#endif
