#include "snesrecomp/game/cpu.h"
#include "snesrecomp/game/trace.h"

#include <stdio.h>
#include <string.h>

/* Compare the outlined helpers with the former inline call envelope. Record
 * memory/probe order and the state visible to each probe, not just final CPU
 * state. Existing native emitter contracts exercise the real unwind engine;
 * this isolated test controls whether that engine accepts a return. */
CpuReturnScope *g_cpu_return_scope;
CpuReturnScope *g_cpu_owned_unwind_scope;
int g_recomp_stack_top;
int g_sr_call_mx_check_enabled = 1;

typedef struct Observation {
    unsigned kind;
    uint32 pc;
    unsigned a, b;
    uint16 stack;
    uint8 bank, paired;
    int depth, active_scope;
} Observation;

typedef struct Snapshot {
    CpuState entered, left;
    uint32 continuation;
    uint16 entry_stack, caller_limit, call_stack;
    uint8 frame_bytes, adjusted, saved_pb;
    int result, parent_restored, owned_cleared, depth;
    unsigned observations;
    Observation events[16];
} Snapshot;

static Snapshot current;
static CpuState *active_cpu;
static CpuReturnScope *active_scope;
static CpuReturnScope *parent_scope;
static int accept_unwind;
static int failures;

static void check(int condition, const char *message) {
    if (!condition) {
        fprintf(stderr, "call boundary: %s\n", message);
        ++failures;
    }
}

static void observe(unsigned kind, uint32 pc, unsigned a, unsigned b) {
    Observation *event;
    if (current.observations >= countof(current.events)) {
        check(0, "observation overflow");
        return;
    }
    event = &current.events[current.observations++];
    event->kind = kind; event->pc = pc; event->a = a; event->b = b;
    event->stack = active_cpu->S;
    event->bank = active_cpu->PB;
    event->paired = active_cpu->host_return_valid;
    event->depth = g_recomp_stack_top;
    event->active_scope = g_cpu_return_scope != NULL && g_cpu_return_scope != parent_scope;
}

void cpu_write8(CpuState *cpu, uint8 bank, uint16 address, uint8 value) {
    check(cpu == active_cpu && bank == 0, "hardware frame writes use bank zero");
    observe(1, address, value, bank);
}

void sr_call_mx_fail(CpuState *cpu, int m, int x, const char *name, uint32 pc) {
    check(cpu == active_cpu && strcmp(name, "Caller") == 0, "M/X probe identity");
    observe(2, pc, (unsigned)m, (unsigned)x);
}

int sr_trace_active(void) { return 1; }
void sr_trace_call(uint32 pc, const char *name, int m, int x, int em, int ex) {
    check(strcmp(name, "Caller") == 0, "recorder caller identity");
    observe(3, pc, (unsigned)(m * 2 + x), (unsigned)(em * 2 + ex));
}

#if SNESRECOMP_TRACE
void cpu_trace_pb_change(CpuState *cpu, uint32 pc, uint8 old_pb,
                         uint8 new_pb, uint8 type) {
    check(cpu == active_cpu && old_pb == cpu->PB, "PB probe precedes mutation");
    observe(type == CPU_TR_JSL ? 4u : 5u, pc, old_pb, new_pb);
}
void cpu_trace_event(CpuState *cpu, uint32 pc, uint8 type, uint8 a, uint16 b) {
    check(cpu == active_cpu && type == CPU_TR_NLR_PROPAGATE, "NLR event type");
    observe(6, pc, a, b);
}
void cpu_trace_mark_nlr_exit(uint8 kind) { observe(7, 0, kind, 0); }
#endif

static int tracked_adjusted;

/* sr_call_site reports a width with no compiled body here. */
static struct { unsigned calls; uint32 address; uint8 m, x; const char *name; } missing_report;
RecompReturn sr_missing_mx_variant_warn(CpuState *cpu, uint32 target_pc24, uint8 requested_m,
                                        uint8 requested_x, const char *function_name) {
    check(cpu == active_cpu, "missing variant names the calling CPU");
    ++missing_report.calls;
    missing_report.address = target_pc24;
    missing_report.m = requested_m; missing_report.x = requested_x;
    missing_report.name = function_name;
    return RECOMP_RETURN_SKIP_2;
}

int cpu_finish_owned_unwind(CpuReturnScope *scope, CpuState *cpu) {
    check(scope == active_scope && cpu == active_cpu, "unwind uses live caller scope");
    observe(8, 0, 0, 0);
    if (!accept_unwind) return 0;
    tracked_adjusted = 1;
    scope->adjusted_return = 1;
    g_cpu_owned_unwind_scope = NULL;
    return 1;
}

/* Frozen reference: order and restoration policy of emitReturnFramePush +
 * emitCall + finishCall before outlining. No production helper calls here. */
static uint16 reference_enter(CpuState *cpu, CpuReturnScope *scope,
        uint8 *saved_pb, int long_call, uint16 ret, uint16 continuation,
        uint16 entry_stack, int m, int x, uint32 site_pc) {
    uint16 call_stack = cpu->S;
    if (long_call) {
        cpu_write8(cpu, 0, cpu->S, cpu->PB);
        cpu->S = (uint16)(cpu->S - 1);
    }
    cpu_write8(cpu, 0, cpu->S, (uint8)(ret >> 8));
    cpu->S = (uint16)(cpu->S - 1);
    cpu_write8(cpu, 0, cpu->S, (uint8)ret);
    cpu->S = (uint16)(cpu->S - 1);
    cpu->host_return_valid = 1;
    cpu_return_scope_begin(scope, cpu, ((uint32)cpu->PB << 16) | continuation,
                           entry_stack, long_call ? 3u : 2u);
    if (long_call) {
        *saved_pb = cpu->PB;
        cpu_trace_pb_change(cpu, 0, *saved_pb, 0x12, CPU_TR_JSL);
        cpu->PB = 0x12;
    }
    sr_call_mx_check(cpu, m, x, "Caller", site_pc);
    return call_stack;
}

static int reference_leave(CpuState *cpu, CpuReturnScope *scope,
        RecompReturn result, uint16 call_stack, int long_call, uint8 saved_pb) {
    if (result == RECOMP_RETURN_PARKED_WAIT) {
        cpu_return_scope_end(scope);
        return result;
    }
    if (result == RECOMP_RETURN_OWNED_UNWIND) {
        if (!cpu_finish_owned_unwind(scope, cpu)) {
            cpu_return_scope_end(scope);
            return result;
        }
        result = RECOMP_RETURN_NORMAL;
    }
    if (long_call) {
        cpu_trace_pb_change(cpu, 0, cpu->PB, saved_pb, CPU_TR_RTL);
        cpu->PB = saved_pb;
    }
    cpu_return_scope_end(scope);
    if (result != RECOMP_RETURN_NORMAL) {
        cpu_trace_event(cpu, 0, CPU_TR_NLR_PROPAGATE, (uint8)result, 0);
        cpu_trace_mark_nlr_exit(BD_EXIT_KIND_SKIP_PROPAGATION);
        return result == RECOMP_RETURN_TAILCALL ? (int)result : (int)result - 1;
    }
    if (!scope->adjusted_return) cpu->S = call_stack;
    return -1;
}

/* What the callee of the case under test does, and what the case saw of the
 * call it was entered by. With sr_call_site this runs as the real callee. */
static struct {
    int long_call, adjusted, invalidated;
    uint16 stack, continuation;
    RecompReturn result;
} callee_case;

static void observe_entered(CpuState *cpu, CpuReturnScope *owner, uint16 call_stack,
                            uint8 saved_pb) {
    const int long_call = callee_case.long_call;
    current.entered = *cpu; current.call_stack = call_stack;
    current.continuation = owner->continuation;
    current.entry_stack = owner->entry_stack;
    current.caller_limit = owner->caller_stack_limit;
    current.frame_bytes = owner->frame_bytes; current.saved_pb = saved_pb;
    check(g_cpu_return_scope == owner && owner->previous == parent_scope &&
          owner->cpu == cpu, "enter installs caller-owned scope");
    check(owner->continuation == (0x800000u | callee_case.continuation),
          "continuation uses live caller PB");
    check(call_stack == callee_case.stack &&
          owner->entry_stack == (uint16)(callee_case.stack - (long_call ? 3 : 2)),
          "frame size and stack wrap");
    /* Simulated callee result: live S/PB must survive parked/outer unwinds,
     * and an adjusted ordinary return must retain the callee's cleanup. */
    cpu->S = 0x1ff8; cpu->PB = 0x34; cpu->host_return_valid = 0;
    owner->adjusted_return = (uint8)callee_case.adjusted;
    tracked_adjusted = callee_case.adjusted;
    g_cpu_owned_unwind_scope = owner;
    if (callee_case.invalidated) g_cpu_return_scope = NULL;
}

static RecompReturn site_callee(CpuState *cpu) {
    CpuReturnScope *owner = g_cpu_return_scope;
    active_scope = owner;
    observe_entered(cpu, owner, (uint16)(owner->entry_stack + owner->frame_bytes),
                    callee_case.long_call ? (uint8)(owner->continuation >> 16) : 0u);
    return callee_case.result;
}

/* mode 0: the frozen inline reference; 1: sr_call_enter and sr_call_leave
 * around the callee; 2: sr_call_site, which is both and the callee between. */
static Snapshot run_case(int mode, int long_call, unsigned mx,
        uint16 stack, int wrap_pc, RecompReturn result, int adjusted,
        int accept, int invalidated) {
    CpuState cpu;
    CpuReturnScope parent, owner;
    uint8 saved_pb = 0;
    uint16 ret = wrap_pc ? 0xffff : 0x8125;
    uint16 continuation = wrap_pc ? 0 : (uint16)(ret + 1);
    /* The JSR or JSL whose return address this is. */
    uint32 site_pc = 0x800000u | (uint16)(ret - (long_call ? 3 : 2));
    uint16 call_stack;
    int next;
    memset(&current, 0, sizeof(current));
    memset(&cpu, 0, sizeof(cpu));
    memset(&parent, 0, sizeof(parent));
    memset(&owner, 0, sizeof(owner));
    cpu.S = stack; cpu.PB = 0x80; cpu.DB = 0x7e;
    cpu.A = 0x1234; cpu.X = 0x5678; cpu.Y = 0x9abc;
    cpu.m_flag = (uint8)(mx >> 1); cpu.x_flag = (uint8)(mx & 1);
    active_cpu = &cpu; active_scope = &owner; parent_scope = &parent;
    accept_unwind = accept;
    callee_case.long_call = long_call; callee_case.adjusted = adjusted;
    callee_case.invalidated = invalidated; callee_case.stack = stack;
    callee_case.continuation = continuation; callee_case.result = result;
    g_recomp_stack_top = 3;
    parent.cpu = &cpu;
    parent.caller_stack_limit = 0x1fff;
    parent.reset_activation_depth = g_recomp_stack_top;
    g_cpu_return_scope = &parent; g_cpu_owned_unwind_scope = NULL;
    /* Deliberately mismatch one width to exercise both diagnostic probes. */
    if (mode == 2) {
        static const SrCallee slots[4] = {site_callee, site_callee, site_callee, site_callee};
        const SrCallRoute route = {0x129000u, slots, NULL};
        const SrCallSite site = {&route, site_pc |
            ((uint32)(cpu.m_flag ^ 1) << 24) | ((uint32)cpu.x_flag << 25) |
            (long_call ? (uint32)SR_CALL_SITE_LONG : 0u)};
        next = sr_call_site(&cpu, 0x1fe0, "Caller", &site);
    } else {
        if (mode == 1) {
            call_stack = long_call ?
                sr_call_enter_long(&cpu, &owner, &saved_pb, 0x12, ret,
                    continuation, 0x1fe0, cpu.m_flag ^ 1, cpu.x_flag, "Caller", site_pc) :
                sr_call_enter(&cpu, &owner, ret, continuation, 0x1fe0,
                    cpu.m_flag ^ 1, cpu.x_flag, "Caller", site_pc);
        } else {
            call_stack = reference_enter(&cpu, &owner, &saved_pb, long_call, ret,
                    continuation, 0x1fe0, cpu.m_flag ^ 1, cpu.x_flag, site_pc);
        }
        observe_entered(&cpu, &owner, call_stack, saved_pb);
        if (mode == 1) {
            next = long_call ? sr_call_leave_long(&cpu, &owner, result, call_stack, saved_pb)
                             : sr_call_leave(&cpu, &owner, result, call_stack);
        } else {
            next = reference_leave(&cpu, &owner, result, call_stack, long_call, saved_pb);
        }
        check(tracked_adjusted == owner.adjusted_return, "adjusted return is tracked");
    }
    check(g_recomp_stack_top == 3, "helpers must not pop the activation");
    if (next >= 0) { observe(9, 0, (unsigned)next, 0); --g_recomp_stack_top; }
    current.left = cpu; current.result = next;
    current.adjusted = (uint8)tracked_adjusted;
    current.parent_restored = g_cpu_return_scope == (invalidated ? NULL : &parent);
    current.owned_cleared = g_cpu_owned_unwind_scope == NULL;
    current.depth = g_recomp_stack_top;
    check(current.parent_restored && current.owned_cleared, "scope teardown, including invalidated chain");
    if (result == RECOMP_RETURN_PARKED_WAIT || (result == RECOMP_RETURN_OWNED_UNWIND && !accept)) {
        check(next == (int)result && cpu.S == 0x1ff8 && cpu.PB == 0x34,
              "parked or outer unwind must retain native state");
    }
    g_cpu_return_scope = NULL; g_cpu_owned_unwind_scope = NULL;
    active_cpu = NULL; active_scope = NULL; parent_scope = NULL;
    return current;
}

/* A width with no compiled body is reported, by address, width and name, and
 * its result leaves the call as a callee's would. */
static void missing_variant_case(void) {
    static const SrCallee slots[4] = {site_callee, site_callee, NULL, site_callee};
    static const char *const missing[4] = {NULL, NULL, "Callee_M1X0", NULL};
    const SrCallRoute route = {0x809000u, slots, missing};
    const SrCallSite site = {&route, 0x808123u | (1u << 24)};
    CpuState cpu;
    CpuReturnScope parent;
    int next;
    memset(&current, 0, sizeof(current));
    memset(&cpu, 0, sizeof(cpu));
    memset(&parent, 0, sizeof(parent));
    cpu.S = 0x1ff0; cpu.PB = 0x80; cpu.m_flag = 1; cpu.x_flag = 0;
    active_cpu = &cpu; active_scope = NULL; parent_scope = &parent;
    parent.cpu = &cpu; parent.caller_stack_limit = 0x1fff;
    g_recomp_stack_top = 3; parent.reset_activation_depth = 3;
    g_cpu_return_scope = &parent; g_cpu_owned_unwind_scope = NULL;
    missing_report.calls = 0;
    next = sr_call_site(&cpu, 0x1fe0, "Caller", &site);
    check(missing_report.calls == 1 && missing_report.address == 0x809000u &&
          missing_report.m == 1 && missing_report.x == 0 &&
          missing_report.name != NULL && strcmp(missing_report.name, "Callee_M1X0") == 0,
          "missing width is reported once with its address, width and name");
    check(next == (int)RECOMP_RETURN_SKIP_2 - 1 && g_cpu_return_scope == &parent,
          "missing width's result propagates and the scope closes");
    g_cpu_return_scope = NULL; active_cpu = NULL; parent_scope = NULL;
}

int main(void) {
    const RecompReturn results[] = { RECOMP_RETURN_NORMAL, RECOMP_RETURN_SKIP_1,
        RECOMP_RETURN_SKIP_2, RECOMP_RETURN_SKIP_3, RECOMP_RETURN_TAILCALL,
        RECOMP_RETURN_PARKED_WAIT, RECOMP_RETURN_OWNED_UNWIND };
    const uint16 stacks[] = {0x1fff, 0x1ff, 1, 0};
    unsigned mx, r, s, flags;
    int long_call;
    for (long_call = 0; long_call <= 1; ++long_call)
        for (mx = 0; mx < 4; ++mx)
            for (r = 0; r < countof(results); ++r)
                for (s = 0; s < countof(stacks); ++s)
                    for (flags = 0; flags < 16; ++flags) {
                        Snapshot before = run_case(0, long_call, mx, stacks[s], flags & 1,
                            results[r], !!(flags & 2), !!(flags & 4), !!(flags & 8));
                        Snapshot after = run_case(1, long_call, mx, stacks[s], flags & 1,
                            results[r], !!(flags & 2), !!(flags & 4), !!(flags & 8));
                        Snapshot site = run_case(2, long_call, mx, stacks[s], flags & 1,
                            results[r], !!(flags & 2), !!(flags & 4), !!(flags & 8));
                        check(memcmp(&before, &after, sizeof(before)) == 0,
                              "outlined envelope differs from inline reference");
                        check(memcmp(&before, &site, sizeof(before)) == 0,
                              "call site differs from inline reference");
                    }
    missing_variant_case();
    if (failures) return 1;
    puts("call boundary: inline/outlined/site state, stack, scope and probe order PASS");
    return 0;
}
