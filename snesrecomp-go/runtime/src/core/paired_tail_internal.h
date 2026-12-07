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
    /* Borrowed first-body override, never selected from live M/X. */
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
uint64 sr_tailcall_context_token(void);
void sr_discard_tailcall_context(uint64 token);
/* Dispatch one body, propagating its outward transfer before a prepared
 * parent unwinds. Uses the same registry/miss/PB/width logic as the driver. */
RecompReturn sr_dispatch_once_from(CpuState *cpu, uint32 pc24,
                                  uint16 miss_stack, uint32 source_pc24);

#endif
