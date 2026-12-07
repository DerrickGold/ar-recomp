// Sampling profiler: a 4096 Hz timer IRQ records the interrupted PC into g_ards_profile.
// The BIOS IRQ entry pushes {r0-r3, r12, lr} at the top of the IRQ stack, so the
// interrupted PC + 4 is the word at __sp_irq - 4. Read the buffer with the runner's
// --dump and summarise with snesds/tools/profile_report.py.
#include <nds.h>

#include "profile.h"

#if defined(ARDS_PROFILE) || defined(ARDS_PROFILE_FROM)  // test builds only

enum { kArdsProfileSamples = 65536 };

volatile struct {
    u32 magic;  // 0x50524F46 ('PROF') once running
    u32 count;  // samples taken (stops at kArdsProfileSamples)
    u32 pc[kArdsProfileSamples];
    u32 r0[kArdsProfileSamples];  // interrupted r0 (a memset/memcpy destination)
} g_ards_profile;

#ifdef ARDS_PROFILE_CALLERS
// Test builds: the interrupted System-mode lr plus the top 4 words of its stack, so a
// report can name who called a leaf like memset (which pushes {r0, lr} first). The
// IRQ dispatcher runs handlers in Undefined mode, so System's sp/lr are untouched.
// Half the sample count: the full 1.3 MB table no longer fits beside the ARM-built core.
// lr + 8 stack words: memset's bulk loop keeps its caller 7 words down.
enum { kArdsProfileCallerSamples = kArdsProfileSamples / 4, kArdsProfileCallerWords = 8 };
volatile u32 g_ards_profile_callers[kArdsProfileCallerSamples][1 + kArdsProfileCallerWords];
#endif

extern u32 __sp_irq[];

#ifdef ARDS_PROFILE_CALLERS
__attribute__((target("arm"), noinline)) static void SystemSpLr(u32 *sp, u32 *lr)
{
    u32 banked[2];
    // STM with ^ stores the User/System bank's sp and lr without leaving this mode.
    asm volatile("stmia %0, {sp, lr}^\n\tnop" : : "r"(banked) : "memory");
    *sp = banked[0];
    *lr = banked[1];
}
#endif

static void Sample(void)
{
    u32 n = g_ards_profile.count;
#ifdef ARDS_PROFILE_CALLERS
    if (n < kArdsProfileCallerSamples) {
#else
    if (n < kArdsProfileSamples) {
#endif
        g_ards_profile.pc[n] = __sp_irq[-1] - 4;
        g_ards_profile.r0[n] = __sp_irq[-6];
#ifdef ARDS_PROFILE_CALLERS
        u32 sp, lr;
        SystemSpLr(&sp, &lr);
        g_ards_profile_callers[n][0] = lr;
        const u32 *stack = (const u32 *)sp;
        for (int i = 0; i < kArdsProfileCallerWords; i++) g_ards_profile_callers[n][1 + i] = stack[i];
#endif
        g_ards_profile.count = n + 1;
    }
}

void ArdsProfile_Start(void)
{
    g_ards_profile.count = 0;
    g_ards_profile.magic = 0x50524F46;
    timerStart(3, ClockDivider_64, TIMER_FREQ_64(4096), Sample);
}
#endif
