#include "snesrecomp/game/cpu.h"
#include "snesrecomp/game/generated_support.h"
#include "snesrecomp/game/trace.h"
#include "paired_tail_internal.h"
#include "runner_internal.h"
#include <stddef.h>

struct PairedTailDriver {
    PairedTailDriver *previous;
    CpuState *cpu;
    uint16 entry_stack;
    uint8 hrv;
    int activation_depth;
};

static RecompReturn dispatch_paired_tail(CpuState *cpu, uint32 pc24,
    uint16 entry_stack, uint8 hrv, uint32 source_pc24,
    bool preserve_live_transport, uint8 live_hrv, uint8 live_pb,
    uint32 native_leaf_pc, SrNativeContinuationLeaf native_leaf,
    uint64 hle_request_serial);
static RecompReturn paired_tail_plain(CpuState *cpu, uint32 pc24,
    uint16 entry_stack, uint8 hrv, uint32 source_pc24);
static RecompReturn paired_tail_resolved(CpuState *cpu, uint32 pc24,
    uint16 entry_stack, uint8 hrv, uint32 source_pc24,
    uint32 leaf_key, SrNativeContinuationLeaf leaf);

/* Physical completion is a one-body boundary, even for inherited HRV0. Keep
 * the real C caller/scopes alive until the selected leaf's RTS/RTL decides all
 * onward control. Generic continuation adoption below remains unchanged.
 * A nonzero hle_request_serial names the HLE request that already installed
 * this completion; it is rewritten in place under that serial. */
static RecompReturn dispatch_physical_footer(CpuState *cpu, uint32 pc24,
        uint32 source_pc24, const SrTailcallEntryContext *context,
        uint64 hle_request_serial) {
    if (hle_request_serial != 0)
        sr_reinstall_hle_tail_context(hle_request_serial, context->entry_stack,
            context->inherited_hrv, true, true, context->live_hrv, context->live_pb);
    else
        sr_inherit_physical_footer_context(context->entry_stack, context->inherited_hrv,
                                           context->live_hrv, context->live_pb);
    sr_set_native_continuation_leaf(context->native_leaf_pc, context->native_leaf);
    const uint64 token = sr_tailcall_context_token();
    const RecompReturn result = sr_dispatch_once_from(cpu, pc24, context->entry_stack,
                                                     source_pc24);
    /* An outward leaf may have replaced the context. Never erase its token. */
    sr_discard_tailcall_context(token);
    return result;
}

RecompReturn cpu_dispatch_physical_footer_from(CpuState *cpu, uint32 pc24,
        RecompReturn (*footer)(CpuState *cpu), uint16 entry_stack, uint8 inherited_hrv,
        uint32 source_pc24) {
    if (cpu == NULL || footer == NULL) return RECOMP_RETURN_NORMAL;
    const SrTailcallEntryContext context = {
        .entry_stack = entry_stack, .inherited_hrv = inherited_hrv,
        .live_hrv = cpu->host_return_valid, .live_pb = cpu->PB,
        .preserve_live_transport = true, .physical_footer = true,
        .native_leaf_pc = pc24, .native_leaf = footer};
    return dispatch_physical_footer(cpu, pc24, source_pc24, &context, 0);
}

RecompReturn cpu_finish_hle_return(CpuState *cpu, RecompReturn result,
        uint16 entry_stack, uint8 hrv) {
    SrTailcallEntryContext context;
    uint64 request_serial = 0;
    if (!sr_take_hle_tail_request(g_recomp_stack_top + 1, &context, &request_serial))
        return result;
    if (result != RECOMP_RETURN_TAILCALL) {
        /* Invalid HLE implementations must not poison a later unrelated call. */
        (void)cpu_take_tailcall_return_context(NULL, NULL);
        return result;
    }
    /* The request already installed this transfer's context; the driver
     * rewrites it in place so the transfer keeps the request's single token. */
    if (context.physical_footer)
        return dispatch_physical_footer(cpu, g_tailcall_pc24, g_tailcall_src24, &context,
                                        request_serial);
    if (!hrv) return result;
    return dispatch_paired_tail(cpu, g_tailcall_pc24, entry_stack, hrv,
        g_tailcall_src24, context.preserve_live_transport, context.live_hrv, context.live_pb,
        context.native_leaf_pc, context.native_leaf, request_serial);
}

/* Keep dispatch-dependent code in its own archive member. Device-only SDK
 * consumers must not acquire a generated dispatch-table link dependency. */
#ifdef SNESRECOMP_PTAIL_STATS
uint32_t g_sr_ptail_stats[256][3];  /* source, target, count; open addressing */
static void ptail_count_stats(uint32 source, uint32 target) {
    uint32_t h = (source * 2654435761u ^ target * 40503u) >> 24;
    for (int i = 0; i < 256; i++, h = (h + 1) & 255u) {
        uint32_t *e = g_sr_ptail_stats[h];
        if (e[2] == 0) { e[0] = source; e[1] = target; }
        if (e[0] == source && e[1] == target) { e[2]++; return; }
    }
}
#endif
static inline RecompReturn tail_transfer(CpuState *cpu, uint32 entry, uint32 target,
                                        uint32 source_pc24, SrNativeContinuationLeaf leaf) {
    const uint16 entry_stack = (uint16)entry;
    const uint8 hrv = (uint8)(entry >> 16);
    SR_CALL_STAT(hrv ? SR_STAT_TAIL_OWNED : SR_STAT_TAIL_UNOWNED);
    if (target & 0x1000000u)
        target = ((uint32)cpu->PB << 16) | (uint16)target;
    const uint32 leaf_key = leaf != NULL ? sr_resolved_leaf_key(cpu, target) : 0;
    if (!hrv) {
        cpu->host_return_valid = hrv;
        sr_tail_inherit_return_context(entry_stack, hrv);
        if (leaf != NULL) {
            g_tailcall_context.native_leaf_pc = leaf_key;
            g_tailcall_context.native_leaf = leaf;
        }
        sr_tail_request(target, entry_stack, source_pc24);
        RecompStackPop();
        return RECOMP_RETURN_TAILCALL;
    }
    RecompStackPop();
#ifdef SNESRECOMP_PTAIL_STATS
    ptail_count_stats(source_pc24, target);
#endif
    if (leaf != NULL)
        return paired_tail_resolved(cpu, target, entry_stack, hrv, source_pc24,
                                    leaf_key, leaf);
    return paired_tail_plain(cpu, target, entry_stack, hrv, source_pc24);
}

NOINLINE RecompReturn sr_tail_transfer(CpuState *cpu, uint32 entry, uint32 target, uint32 source_pc24) {
    return tail_transfer(cpu, entry, target, source_pc24, NULL);
}

RecompReturn sr_indirect_tail_transfer(CpuState *cpu, uint32 entry,
                                      uint32 target, uint32 source_pc24) {
    if ((uint8)(entry >> 16) && cpu_accept_indirect_return(cpu, (uint16)entry, target)) {
        cpu_trace_resolved_dispatch(cpu, target, source_pc24);
        RecompStackPop();
        return RECOMP_RETURN_NORMAL;
    }

    const SrNativeContinuationLeaf leaf = sr_lookup_indirect_dispatch(cpu, target);
    if (leaf == NULL) {
        cpu_trace_trapped_dispatch(cpu, target, source_pc24);
        RecompStackPop();
        return cpu_trace_unresolved_indirect_jump(cpu, source_pc24);
    }
#if SNESRECOMP_SEMANTIC_DISPATCH_TRACE
    cpu_trace_resolved_dispatch(cpu, target, source_pc24);
#endif
    cpu->PB = (uint8)(target >> 16);
#if !SNESRECOMP_SEMANTIC_DISPATCH_TRACE
    if (!sr_runner_event_enabled(SR_EVENT_MASK_DYNAMIC_DISPATCH))
        return tail_transfer(cpu, entry, target, source_pc24, leaf);
#endif
    return sr_tail_transfer(cpu, entry, target, source_pc24);
}

RecompReturn cpu_dispatch_paired_tail_from(CpuState *cpu, uint32 pc24,
        uint16 entry_stack, uint8 hrv, uint32 source_pc24) {
#ifdef SNESRECOMP_PTAIL_STATS
    ptail_count_stats(source_pc24, pc24);
#endif
    return paired_tail_plain(cpu, pc24, entry_stack, hrv, source_pc24);
}

RecompReturn cpu_dispatch_native_continuation_from(CpuState *cpu, uint32 pc24,
        uint16 entry_stack, uint8 inherited_hrv, uint32 source_pc24) {
    const uint8 live_hrv = cpu->host_return_valid;
    const uint8 live_pb = cpu->PB;
    if (inherited_hrv)
        return dispatch_paired_tail(cpu, pc24, entry_stack, inherited_hrv,
                                    source_pc24, true, live_hrv, live_pb, 0, NULL, 0);
    sr_inherit_native_continuation_context(entry_stack, inherited_hrv, live_hrv, live_pb);
    const uint64 token = sr_tailcall_context_token();
    /* Return an outward native tail before the prepared parent unwinds. A
     * looping driver here would run that target inside the stale parent. */
    const RecompReturn result = sr_dispatch_once_from(cpu, pc24, entry_stack,
                                                     source_pc24);
    sr_discard_tailcall_context(token);
    return result;
}

RecompReturn cpu_dispatch_native_continuation_leaf_from(CpuState *cpu, uint32 pc24,
        RecompReturn (*leaf)(CpuState *cpu), uint16 entry_stack, uint8 inherited_hrv,
        uint32 source_pc24) {
    if (cpu == NULL || leaf == NULL) return RECOMP_RETURN_NORMAL;
    const uint8 live_hrv = cpu->host_return_valid;
    const uint8 live_pb = cpu->PB;
    if (inherited_hrv)
        return dispatch_paired_tail(cpu, pc24, entry_stack, inherited_hrv,
                                    source_pc24, true, live_hrv, live_pb, pc24 & 0xffffffu, leaf, 0);
    sr_inherit_native_continuation_context(entry_stack, inherited_hrv, live_hrv, live_pb);
    sr_set_native_continuation_leaf(pc24, leaf);
    const uint64 token = sr_tailcall_context_token();
    const RecompReturn result = sr_dispatch_once_from(cpu, pc24, entry_stack, source_pc24);
    sr_discard_tailcall_context(token);
    return result;
}


#if defined(__GNUC__) || defined(__clang__)
#define PAIRED_TAIL_INLINE static inline __attribute__((always_inline))
#else
#define PAIRED_TAIL_INLINE static inline
#endif

/* One body, compiled twice: dispatch_paired_tail takes every argument, and
 * paired_tail_plain is the transfer between two generated functions, which
 * carries ownership and nothing else. Nearly every transfer a game makes is
 * the plain one, and with its six constant arguments folded it is about half
 * the code. */
PAIRED_TAIL_INLINE RecompReturn paired_tail_body(CpuState *cpu, uint32 pc24,
        uint16 entry_stack, uint8 hrv, uint32 source_pc24,
        bool preserve_live_transport, uint8 live_hrv, uint8 live_pb,
        uint32 native_leaf_pc, SrNativeContinuationLeaf native_leaf,
        uint64 hle_request_serial) {
    PairedTailDriver *owner = g_sr_paired_tail_driver;
    int adopted = 0;
    /* A requester whose context lies below native S has already discarded
     * its own entry frame (for example PLA, then a jump into caller code).
     * Inner drivers whose activation entry also lies below native S are dead
     * for the same reason. When S is exactly the entry of the nearest live
     * owner, no suspended inner C frame can resume by a native return: hand
     * the transfer back to that owner instead of nesting a driver around a
     * stale context. Foreign or partially popped drivers are barriers. As
     * with moved-return ownership, wrapping/non-WRAM stacks are not inferred. */
    if (owner != NULL && !cpu->emulation && cpu->S <= 0x1fffu &&
        entry_stack < cpu->S) {
        PairedTailDriver *live = owner;
        int skipped = 0;
        while (live != NULL && live->cpu == cpu && live->entry_stack < cpu->S) {
            live = live->previous;
            ++skipped;
        }
        if (live != NULL && live->cpu == cpu && cpu->S == live->entry_stack &&
            live->activation_depth <= g_recomp_stack_top) {
            owner = live;
            entry_stack = live->entry_stack;
            hrv = live->hrv;
            adopted = 1;
            if (skipped != 0) {
                g_sr_paired_tail_owner = live;
            }
        }
    }
    if (hle_request_serial != 0)
        sr_reinstall_hle_tail_context(hle_request_serial, entry_stack, hrv,
                                      preserve_live_transport, false, live_hrv, live_pb);
    else if (preserve_live_transport)
        sr_inherit_native_continuation_context(entry_stack, hrv, live_hrv, live_pb);
    else
        sr_tail_inherit_return_context(entry_stack, hrv);
    if (native_leaf != NULL && g_tailcall_context_valid) {
        g_tailcall_context.native_leaf_pc = native_leaf_pc;
        g_tailcall_context.native_leaf = native_leaf;
    }
    const uint64 token = sr_tail_context_token();
    if (owner != NULL && owner->cpu == cpu && owner->entry_stack == entry_stack &&
        (adopted || owner->activation_depth == g_recomp_stack_top)) {
        SR_CALL_STAT(SR_STAT_PAIRED_HANDED_UP);
        sr_tail_request(pc24, entry_stack, source_pc24);
        return RECOMP_RETURN_TAILCALL;
    }
    SR_CALL_STAT(SR_STAT_PAIRED_DRIVER);
    PairedTailDriver driver = {g_sr_paired_tail_driver, cpu, entry_stack, hrv,
                               g_recomp_stack_top};
    g_sr_paired_tail_driver = &driver;
    RecompReturn result = cpu_dispatch_pc_from(cpu, pc24, entry_stack, source_pc24);
    while (result == RECOMP_RETURN_TAILCALL && g_sr_paired_tail_owner == &driver) {
        /* A deeper transfer adopted this driver through dead inner drivers. */
        g_sr_paired_tail_owner = NULL;
        result = cpu_dispatch_pc_from(cpu, g_tailcall_pc24, g_tailcall_miss_s,
                                      g_tailcall_src24);
    }
    g_sr_paired_tail_driver = driver.previous;
    /* A missing body or an HLE without a generated prologue must not leak
     * this one-shot context into an unrelated later function. An adopted
     * transfer still unwinding outward keeps its context for the owner. */
    if (preserve_live_transport)
        sr_discard_tailcall_context(token);
    else if (result != RECOMP_RETURN_TAILCALL || g_sr_paired_tail_owner == NULL)
        sr_tail_drop_context();
    return result;
}

static RecompReturn dispatch_paired_tail(CpuState *cpu, uint32 pc24,
        uint16 entry_stack, uint8 hrv, uint32 source_pc24,
        bool preserve_live_transport, uint8 live_hrv, uint8 live_pb,
        uint32 native_leaf_pc, SrNativeContinuationLeaf native_leaf,
        uint64 hle_request_serial) {
    return paired_tail_body(cpu, pc24, entry_stack, hrv, source_pc24,
                            preserve_live_transport, live_hrv, live_pb, native_leaf_pc,
                            native_leaf, hle_request_serial);
}

static NOINLINE RecompReturn paired_tail_plain(CpuState *cpu, uint32 pc24,
        uint16 entry_stack, uint8 hrv, uint32 source_pc24) {
    return paired_tail_body(cpu, pc24, entry_stack, hrv, source_pc24, false, hrv, 0, 0, NULL, 0);
}


/* Like the plain transfer, a resolved indirect jump only carries ownership.
 * Compile it separately from native/HLE continuations so it needn't set up
 * live transport or a physical completion context. */
static NOINLINE RecompReturn paired_tail_resolved(CpuState *cpu, uint32 pc24,
        uint16 entry_stack, uint8 hrv, uint32 source_pc24,
        uint32 leaf_key, SrNativeContinuationLeaf leaf) {
    return paired_tail_body(cpu, pc24, entry_stack, hrv, source_pc24,
                            false, hrv, 0, leaf_key, leaf, 0);
}
