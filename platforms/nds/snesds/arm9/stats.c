// Bottom-screen hardware metrics (docs/BUILDING.md, "Bottom-screen metrics"): frame rate,
// ARM9/ARM7 load and main RAM use by source, redrawn on the sub-screen console about
// twice a second. Build with ARDS_CFLAGS=-DARDS_STATS=0 to leave the console to printf.
#include <nds.h>
#include <malloc.h>
#include <stdio.h>

#include "ards_shared.h"
#include "snes/apu.h"
#include "snes/cart.h"
#include "snes/ppu.h"
#include "snes/snes.h"
#include "snesrecomp/game_runtime.h"

#include "stats.h"
#include "video.h"
#include "rom_shadow.h"

#if ARDS_STATS

u32 ArdsClock(void);  // main.c: bus/64 = 523656 Hz
extern Snes *g_snes;  // core/common_cpu_infra.c
extern u32 g_ards_vblanks;  // video_hw.c / main.c (software video)

// Linker symbols (BlocksDS ds_arm9.ld): the program's sections in main RAM, ITCM and DTCM.
extern char __text_start[], __text_end[], __exidx_end[], __data_start[], __data_end[];
extern char __bss_start[], __bss_end__[], __end__[];
extern char __itcm_start[], __itcm_end[], __dtcm_start[], __sbss_end[];

enum {
    kClockHz = 523656,
    kRedrawTicks = kClockHz >> 1,  // ~0.5 s
    kStockRam = 4 << 20,           // a retail DS Lite
    kMainRam = ARDS_STOCK_RAM ? kStockRam : (32 << 20),
    // ARM9/ARM7 shared area actually used by the audio path (ards_shared.h): the header
    // page, the event ring and the ARM7-private region (pitch table, events, PCM, echo).
    kAudioShared = ARDS_RING_OFFSET + ARDS_RING_WORDS * 4u + ARDS_ARM7_PRIVATE_SIZE,
};

static PrintConsole s_con;  // rows 0-21 of the sub-screen console; logs keep rows 22-23
static PrintConsole *s_log;

static const char *s_title;  // the game's descriptor title

void ArdsStats_Init(PrintConsole *log, const char *title)
{
    s_title = title;
    // Two windows over the one console map: the panel never scrolls, and printf/stderr
    // (startup lines, warnings) scroll only inside the bottom two rows.
    s_log = log;
    s_con = *log;
    consoleSetWindow(&s_con, 0, 0, 32, 22);
    consoleSetWindow(log, 0, 22, 32, 2);
}

static struct {
    bool drawn;
    u32 clock, frames, vblanks, commits, arm7_busy, arm7_dsp;
    u32 frame_busy_sum, frame_busy_max, frame_count;
    u32 heap_peak;
} s;

// Bytes as "12.34M" (or "123K" below 1 MB), no floating point.
static void Size(char *out, u32 bytes)
{
    if (bytes < (1u << 20))
        sprintf(out, "%4luK", (unsigned long)((bytes + 512u) >> 10));
    else {
        const u32 centi = (u32)(((uint64_t)bytes * 100u + (1u << 19)) >> 20);
        sprintf(out, "%lu.%02luM", (unsigned long)(centi / 100u), (unsigned long)(centi % 100u));
    }
}

static u32 Percent(u32 part, u32 whole) { return whole ? (u32)((uint64_t)part * 100u / whole) : 0; }

static void Row(int row, const char *label, u32 bytes, u32 of)
{
    char b[16];
    Size(b, bytes);
    printf("\x1b[%d;0H%-11s%8s %3lu%%      ", row, label, b, (unsigned long)Percent(bytes, of));
}

void ArdsStats_Frame(u32 busy_ticks)
{
    s.frame_busy_sum += busy_ticks;
    if (busy_ticks > s.frame_busy_max) s.frame_busy_max = busy_ticks;
    s.frame_count++;

    const u32 now = ArdsClock();
    if (s.drawn && now - s.clock < kRedrawTicks) return;

    ArdsShared *sh = (ArdsShared *)ARDS_SHARED_ARM9;
    DC_InvalidateRange((void *)&sh->ring_read, 32);  // the ARM7's cache line
    const u32 arm7_busy = sh->busy_ticks, arm7_dsp = sh->dsp_ticks;
    const u32 frames = s.frame_count, vblanks = g_ards_vblanks;
    const u32 commits = ARDS_VIDEO_SW ? frames : g_ards_video_hw_stats.commits;
    const struct mallinfo mi = mallinfo();
    if (mi.uordblks > s.heap_peak) s.heap_peak = (u32)mi.uordblks;

    if (!s_log) return;
    fflush(stdout);
    consoleSelect(&s_con);
    if (!s.drawn) {
        printf("\x1b[2J");
        s.drawn = true;
    } else {
        const u32 dt = now - s.clock;
        const u32 fps10 = (u32)((uint64_t)(frames - s.frames) * kClockHz * 10u / dt);
        const u32 shown10 = (u32)((uint64_t)(commits - s.commits) * kClockHz * 10u / dt);
        const u32 vbl10 = (u32)((uint64_t)(vblanks - s.vblanks) * kClockHz * 10u / dt);
        const u32 n = frames - s.frames;
        const u32 avg = n ? s.frame_busy_sum / n : 0;
        // ArdsClock ticks -> tenths of a millisecond: t * 10000 / 523656.
        const u32 avg_ms10 = (u32)((uint64_t)avg * 10000u / kClockHz);
        const u32 max_ms10 = (u32)((uint64_t)s.frame_busy_max * 10000u / kClockHz);
        printf("\x1b[0;0H%-17s%s video", s_title, ARDS_VIDEO_SW ? "software" : "hardware");
        printf("\x1b[2;0HGame %2lu.%lu fps  (%3lu%% speed)   ", (unsigned long)(fps10 / 10u),
               (unsigned long)(fps10 % 10u), (unsigned long)(fps10 / 6u));  // fps10 * 100 / 600
        printf("\x1b[3;0HShown %2lu.%lu fps  vblank %2lu.%lu  ", (unsigned long)(shown10 / 10u),
               (unsigned long)(shown10 % 10u), (unsigned long)(vbl10 / 10u), (unsigned long)(vbl10 % 10u));
        printf("\x1b[4;0HARM9 %3lu%%  frame %2lu.%lu/%2lu.%lums  ",
               (unsigned long)Percent(s.frame_busy_sum, dt), (unsigned long)(avg_ms10 / 10u),
               (unsigned long)(avg_ms10 % 10u), (unsigned long)(max_ms10 / 10u),
               (unsigned long)(max_ms10 % 10u));
        printf("\x1b[5;0HARM7 %3lu%%  (SPC %lu%%, DSP %lu%%)    ",
               (unsigned long)Percent((arm7_busy - s.arm7_busy) + (arm7_dsp - s.arm7_dsp), dt),
               (unsigned long)Percent(arm7_busy - s.arm7_busy, dt),
               (unsigned long)Percent(arm7_dsp - s.arm7_dsp, dt));
    }

    // Main RAM by source. Program sections from the linker; heap from mallinfo, with the
    // big known blocks named (the rest: game coroutine stack, replay, small objects).
    const u32 code = (u32)(__text_end - __text_start);
    const u32 rodata = (u32)(__exidx_end - __text_end);
    const u32 data = (u32)(__data_end - __data_start);
    const u32 bss = (u32)(__bss_end__ - __bss_start);
    const u32 heap = (u32)mi.uordblks;
    u32 used = code + rodata + data + bss + heap + kAudioShared;
    u32 rom = 0, ppu = 0, apu = 0;
    if (g_snes) {
        if (g_snes->cart) rom = g_snes->cart->romSize + g_snes->cart->ramSize;
        if (g_snes->ppu) ppu = sizeof(Ppu);
        if (g_snes->apu) apu = sizeof(Apu);
    }
    u32 known = rom + ppu + apu;
#if ARDS_STOCK_RAM
    used += ARDS_STOCK_GAME_STACK_SIZE;
#endif
#if ARDS_ROM_SHADOW || ARDS_ROM_PAGING
    const SnesDsRomShadowStats *rom_stats = &g_ards_rom_shadow_stats;
#if ARDS_STOCK_RAM
    used += rom_stats->capacity_bytes;
#if ARDS_STOCK_NATIVE_CODE_CACHE
    used += ARDS_STOCK_CODE_CACHE_SIZE;
#endif
#else
    known += rom_stats->capacity_bytes;
#endif
#endif
    char b[16], c[16];
    Size(b, used);
    printf("\x1b[7;0HMain RAM %8s  %2lu%% of %uM  ", b,
           (unsigned long)Percent(used, kMainRam), (unsigned)(kMainRam >> 20));
#if !ARDS_STOCK_RAM
    printf("\x1b[8;0H         (%lu%% of a stock 4M)   ", (unsigned long)Percent(used, kStockRam));
#endif
    Row(9, " code", code, used);
    Row(10, " rodata", rodata, used);
    Row(11, " data+bss", data + bss, used);
    Row(12, " heap", heap, used);
    Row(13, "  ROM+SRAM", rom, used);
    Row(14, "  PPU", ppu, used);
    Row(15, "  APU", apu, used);
    Row(16, "  other", heap > known ? heap - known : 0, used);
    Row(17, " audio ring", kAudioShared, used);
    Size(b, s.heap_peak);
    Size(c, (u32)mi.arena);
    printf("\x1b[18;0Hheap peak %s  arena %s  ", b, c);
    Size(b, (u32)mi.fordblks);
    printf("\x1b[19;0Hheap free in arena %s      ", b);
#if ARDS_ROM_SHADOW || ARDS_ROM_PAGING
    printf("\x1b[20;0H ROM %luK %lu loads, peak %lu    ", (unsigned long)(rom_stats->capacity_bytes >> 10),
           (unsigned long)rom_stats->loads, (unsigned long)rom_stats->worst_frame_loads);
#endif
    printf("\x1b[21;0HITCM %2luK/32K   DTCM %2luK/16K  ",
           (unsigned long)((__itcm_end - __itcm_start + 1023) >> 10),
           (unsigned long)((__sbss_end - __dtcm_start + 1023) >> 10));

    fflush(stdout);
    consoleSelect(s_log);
    s.clock = now;
    s.frames = frames;
    s.vblanks = vblanks;
    s.commits = commits;
    s.arm7_busy = arm7_busy;
    s.arm7_dsp = arm7_dsp;
    s.frame_busy_sum = 0;
    s.frame_busy_max = 0;
}

#endif
