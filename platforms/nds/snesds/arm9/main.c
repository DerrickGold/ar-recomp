// snes-ds host driver: bring up the SNES runtime for the game's descriptor, load the
// player's ROM from NitroFS or DLDI, run one SNES frame per DS VBlank.
#include <nds.h>
#include <filesystem.h>
#include <fat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "snesrecomp/game/bootstrap.h"
#include "snesrecomp/game/runtime.h"
#include "ards_shared.h"
#ifdef ARDS7_BENCH  // test builds: hand the ARM7 an ARAM image (build/spc/aram.bin) to benchmark
__asm__(".section .rodata\n.balign 4\n.global g_ards_bench_aram\ng_ards_bench_aram: .incbin \"build/spc/aram.bin\"\n.text");
extern const uint8_t g_ards_bench_aram[0x10000];
#endif
#include "snes/snes.h"
#include "snes/apu.h"
#include "rom_shadow.h"
#include "sha256.h"
#if ARDS_ROM_SHADOW
#include "snes/rom.h"
#endif
extern Snes *g_snes;
void ArdsApu7_Init(bool live_ports);
void ArdsApu7_SetLivePorts(void);
void ArdsApu7_Flush(void);
void ArdsApu7_SetPolicy(void (*policy)(Apu *, uint8_t, uint8_t));
#ifdef ARDS_SPC_HIST
uint8_t g_ards_spc_ram[0x10000];
uint64_t g_spc_pc_histogram[0x10000];
#endif
#include "snesds.h"
#include "snesrecomp/platform_hooks.h"
#include "video.h"
#include "profile.h"
#include "stats.h"

// Debug block for the headless runner (--dump/--expect): find its address with nm.
volatile struct {
    u32 magic;      // 0xA4DA0001 once the runtime is up
    u32 frames;     // SNES frames run
    u32 stage;      // last stage reached (see main)
    u32 rom_size;
    u32 exit_code;  // set by __wrap_exit/__wrap_abort
    u32 exit_caller;
    u32 idle_ticks;  // ARM9 time spent waiting for vblank (ArdsClock ticks)
    u32 clock;       // ArdsClock at the end of the last SNES frame
    u32 rom_addr;    // the cart's ROM copy (the runner's --romwatch pointer)
} g_ards_debug;

// Benchmark clock: timers 0+1 cascaded at bus/64 (33513982/64 = 523656 Hz), 32 bits
// (wraps after ~2.3 h). Busy time = clock - idle_ticks; tools read both via --dump, so
// speed can be measured even when the game is capped at 60 fps.
u32 g_ards_idle_ticks;
u32 g_ards_vblanks;  // DS vblanks seen (video_hw.c's IRQ, or the software loop's wait)
#ifdef ARDS_FRAMETIME
uint16_t g_ards_frametime[16384];
#endif
static void ArdsClockStart(void)
{
    TIMER_CR(0) = 0;
    TIMER_CR(1) = 0;
    TIMER_DATA(0) = 0;
    TIMER_DATA(1) = 0;
    TIMER_CR(1) = TIMER_ENABLE | TIMER_CASCADE;
    TIMER_CR(0) = TIMER_ENABLE | TIMER_DIV_64;
}
u32 ArdsClock(void)
{
    u16 hi, lo;
    do {
        hi = TIMER_DATA(1);
        lo = TIMER_DATA(0);
    } while (hi != TIMER_DATA(1));
    return (u32)hi << 16 | lo;
}

// crt0 sets the heap from the retail RAM size (it ends below 0x02400000). Move it to the
// free 8 MB in the 32 MB layout before anything allocates (see ds_arm9_32mb.mem).
extern char *fake_heap_start, *fake_heap_end;
void ArdsCacheRegion3(void);  // coroutine.S
__attribute__((constructor(101))) static void ArdsHeapInit(void)
{
#if ARDS_STOCK_RAM
    fake_heap_end = (char *)ARDS_STOCK_HEAP_END;
#else
    ArdsCacheRegion3();
    fake_heap_start = (char *)0x0C800000;
    fake_heap_end = (char *)0x0CFFF000;
#endif
}

// exit()/abort() would power the console off and lose the message. Halt instead, with the
// caller recorded for --dump and addr2line. Linked with -Wl,--wrap=exit,--wrap=abort.
__attribute__((noreturn)) static void ArdsHalt(u32 code, void *caller)
{
    g_ards_debug.exit_code = code;
    g_ards_debug.exit_caller = (u32)caller;
    fflush(stdout);
    fflush(stderr);
    printf("\nexit(%ld) from %p\n", (long)code, caller);
    while (1) swiWaitForVBlank();
}
void __wrap_exit(int code) { ArdsHalt((u32)code, __builtin_return_address(0)); }
void __wrap_abort(void) { ArdsHalt(0xABAB, __builtin_return_address(0)); }

static bool VerifyExternalRom(FILE *file, const char *expected)
{
    if (!expected || strlen(expected) != 64) return false;
    static const char hex[] = "0123456789abcdef";
    uint8_t bytes[1024], digest[32];
    Sha256Context hash;
    sha256_init(&hash);
    size_t count;
    while ((count = fread(bytes, 1, sizeof bytes, file)) != 0)
        sha256_update(&hash, bytes, count);
    if (ferror(file) || fseek(file, 0, SEEK_SET)) return false;
    sha256_final(&hash, digest);
    for (unsigned i = 0; i < sizeof digest; ++i) {
        if (expected[2 * i] != hex[digest[i] >> 4] ||
            expected[2 * i + 1] != hex[digest[i] & 15u])
            return false;
    }
    return true;
}

static FILE *OpenRom(const SnesDsGame *game, const char **path)
{
    *path = "nitro:/rom.sfc";
    FILE *file = fopen(*path, "rb");
    if (file) return file;
    if (!game->external_rom) {
        printf("Missing %s\n", *path);
        return NULL;
    }

    *path = game->external_rom;
    if (!fatInit(2, false)) {
        printf("DLDI mount failed. Place the retail ROM at %s\n", *path);
        return NULL;
    }
    file = fopen(*path, "rb");
    if (!file) {
        printf("Missing %s\n", *path);
        return NULL;
    }
    if (!VerifyExternalRom(file, game->external_rom_sha256)) {
        printf("ROM mismatch. Use the matching headerless ROM at %s\n", *path);
        fclose(file);
        return NULL;
    }
    printf("Using external ROM %s\n", *path);
    return file;
}

#if !ARDS_ROM_PAGING
static uint8_t *LoadRom(FILE *file, size_t *size)
{
    const long n = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    uint8_t *data = n > 0 && fseek(file, 0, SEEK_SET) == 0 ? malloc((size_t)n) : NULL;
    if (data && fread(data, 1, (size_t)n, file) != (size_t)n) {
        free(data);
        data = NULL;
    }
    fclose(file);
    *size = data ? (size_t)n : 0;
    return data;
}
#endif

// RtlRunFrame's packed pad: the SNES serial order, bit 0 = B .. bit 11 = R.
static uint32_t ArdsReadPad(const SnesDsGame *game)
{
    scanKeys();
    const uint32_t k = keysHeld();
    static const struct { uint16_t ds; uint8_t snes_bit; } kMap[] = {
        {KEY_B, 0}, {KEY_Y, 1}, {KEY_SELECT, 2}, {KEY_START, 3}, {KEY_UP, 4}, {KEY_DOWN, 5},
        {KEY_LEFT, 6}, {KEY_RIGHT, 7}, {KEY_A, 8}, {KEY_X, 9}, {KEY_L, 10}, {KEY_R, 11},
    };
    uint32_t pad = 0;
    for (unsigned i = 0; i < sizeof kMap / sizeof kMap[0]; i++)
        if (k & kMap[i].ds) pad |= 1u << kMap[i].snes_bit;
    if (game->pad) pad = game->pad(pad, g_ards_debug.frames);
#ifdef ARDS_PAD_HOLD  // test builds: hold these pad bits from frame ARDS_PAD_FROM (Right = 0x80)
    if (g_ards_debug.frames >= ARDS_PAD_FROM) pad |= ARDS_PAD_HOLD;
#endif
#ifdef ARDS_AUTOPLAY
    // Test builds (headless runs can't press keys): every 64 frames tap START, A, then B.
    static const uint8_t kTaps[3] = {3, 8, 0};
    const uint32_t f = g_ards_debug.frames;
    if (f >= 1500 && (f & 63) < 4) pad |= 1u << kTaps[(f >> 6) % 3];
#endif
    return pad;
}

#ifndef ARDS_SPC_HLE
#define ARDS_SPC_HLE 1
#endif

int SnesDs_Run(const SnesDsGame *game)
{
#if ARDS_CHUNK_APU_TRANSFERS
    g_sr_apu_packet_wait = game->spc_live_ports ? game->spc_packet_wait : NULL;
#endif
    if (game->spc_live_ports) ArdsApu7_SetLivePorts();
    else if (ARDS_SPC_HLE && game->spc_port_write) ArdsApu7_SetPolicy(game->spc_port_write);
#if defined(ARDS_DMA_FAST) && !ARDS_DMA_FAST  // test builds: -DARDS_DMA_FAST=0 compares the per-byte path
    g_sr_dma_fast = false;
#endif
#ifdef ARDS_APU_TRACE  // test builds: CPU port writes and uploads into the APU trace ring
    { extern void ArdsApuTrace(unsigned kind, unsigned value); g_sr_apu_trace = ArdsApuTrace; }
#endif
    // The text console uses VRAM H: stock-RAM builds give banks C and D to the ARM7.
    videoSetModeSub(MODE_0_2D);
    vramSetBankH(VRAM_H_SUB_BG);
    PrintConsole *console = consoleInit(NULL, 0, BgType_Text4bpp, BgSize_T_256x256, 15, 0, false, true);
    ArdsApu7_Init(game->spc_live_ports);  // before the runtime resets the APU: the ARM7 replays from here
    defaultExceptionHandler();  // red register dump on data/prefetch aborts
#if ARDS_VIDEO_SW
    ArdsVideo_Init(game->sw_frame, game->crop_top);
#else
    ArdsVideoHw_Init(game->crop_top);
    ArdsVideoHw_SetSplitCrop(game->split_top, game->split_lower);
#endif
    printf("%s (%s video)\n", game->title, ARDS_VIDEO_SW ? "software" : "hardware");
    ArdsStats_Init(console, game->title);  // after the banner: from here logs use the bottom 2 rows
    g_ards_debug.stage = 1;

    if (!nitroFSInit(NULL)) { printf("NitroFS init failed\n"); goto halt; }
#ifdef ARDS_REPLAY_CHECKPOINT
    u32 replay_checkpoint = 0;
    FILE *checkpoint = fopen("nitro:/checkpoint.bin", "rb");
    if (checkpoint) {
        if (fread(&replay_checkpoint, sizeof replay_checkpoint, 1, checkpoint) != 1)
            replay_checkpoint = 0;
        fclose(checkpoint);
    }
#endif
    const char *rom_path;
    FILE *rom_file = OpenRom(game, &rom_path);
    if (!rom_file) goto halt;
#if ARDS_ROM_PAGING
    SrRomInfo rom_info;
    if (!SnesDs_RomPagedInit(rom_file, &rom_info)) {
        printf("ROM paging init failed for %s\n", rom_path);
        goto halt;
    }
    const size_t rom_size = rom_info.payload_size;
    g_ards_debug.rom_size = rom_size;
    g_ards_debug.stage = 2;
    if (RtlRegisterGame(game->module) != SR_RESULT_OK ||
        !SnesInitPaged(rom_info.mapping, (int)rom_size, (int)rom_info.ram_size)) {
        printf("Paged SNES initialization failed\n");
        goto halt;
    }
#else
    size_t rom_size = 0;
    uint8_t *rom = LoadRom(rom_file, &rom_size);
    if (!rom) { printf("Could not read %s\n", rom_path); goto halt; }
    g_ards_debug.rom_size = rom_size;
    g_ards_debug.stage = 2;

    if (RtlRegisterGame(game->module) != SR_RESULT_OK) {
        printf("RtlRegisterGame failed\n");
        free(rom);
        goto halt;
    }
    if (!SnesInit(rom, (int)rom_size)) {
        printf("SnesInit failed\n");
        free(rom);
        goto halt;
    }
#if ARDS_ROM_SHADOW
    SrRomInfo rom_info;
    const bool rom_ok = sr_rom_analyze(rom, rom_size, &rom_info) == SR_ROM_OK &&
        SnesDs_RomShadowInit(rom_path, rom, rom_size, rom_info.payload_offset,
                             g_snes->cart->rom, g_snes->cart->romSize);
#endif
    free(rom);  // the cart holds its own copy (cart_load)
#if ARDS_ROM_SHADOW
    if (!rom_ok) goto halt;
#endif
    g_ards_debug.rom_addr = (u32)g_snes->cart->rom;
#endif
    if (!game->boot()) goto halt;
#if ARDS_ROM_SHADOW || ARDS_ROM_PAGING
    SnesDs_RomShadowBootEnd();
#endif
    g_ards_debug.stage = 3;
    g_ards_debug.magic = 0xA4DA0001;
#ifdef ARDS_PROFILE  // test builds: the 4096 Hz sampler and its 512 KB table
    ArdsProfile_Start();
#endif
    { extern void ArdsApuTrace_Start(void); ArdsApuTrace_Start(); }
    printf("Runtime up, ROM %u bytes\n", (unsigned)rom_size);
    ArdsClockStart();
#ifdef ARDS7_BENCH
    { ArdsShared *sh = (ArdsShared *)ARDS_SHARED_ARM9;
      memcpy((void *)(ARDS_SHARED_ARM9 + ARDS_BENCH_OFFSET), g_ards_bench_aram, 0x10000);
      DC_FlushAll(); sh->bench_flag = 1; DC_FlushAll(); }
#endif
    g_snes->apu->auditWritesEnabled = true;  // uploads mark ARAM bytes for the ARM7 (apu7_link.c)
#ifdef ARDS_SPC_HIST  // test builds (with -DARDS_SPC_HLE=0): SPC700 PC histogram + ARAM at the stop frame
    apu_setSpcPcHistogram(g_spc_pc_histogram);
    g_snes->apu->diagnosticCountersEnabled = true;
#endif

    while (1)
    {
#if ARDS_VIDEO_SW
        { const u32 t0 = ArdsClock(); swiWaitForVBlank(); g_ards_idle_ticks += ArdsClock() - t0; g_ards_vblanks++; }
#endif
        g_ards_debug.stage = 10;
        { extern uint32_t g_ards_apu_trace_frame; g_ards_apu_trace_frame = g_ards_debug.frames; }
        RtlRunFrame(ArdsReadPad(game));
        g_ards_debug.stage = 11;
#if ARDS_VIDEO_SW
        (void)RtlGameDrawPpuFrame();
        ArdsVideo_Present();
#else
        // The scanout still runs HDMA and the game's line IRQ, but draws no pixels.
        ArdsVideoHw_BeginScanout();
        (void)RtlGameDrawPpuFrame();
        ArdsVideoHw_Prepare();  // the vblank IRQ uploads it
#endif
        if (game->frame_end) game->frame_end();
        ArdsApu7_Flush();  // this frame's APU events to the ARM7
#if ARDS_ROM_SHADOW || ARDS_ROM_PAGING
        SnesDs_RomShadowFrameEnd();
#endif
        g_ards_debug.stage = 12;
#ifdef ARDS_FRAMETIME  // test builds: busy ArdsClock ticks per SNES frame (8728 = 1/60 s)
        {
            extern uint16_t g_ards_frametime[16384];
            const u32 busy = (ArdsClock() - g_ards_debug.clock) - (g_ards_idle_ticks - g_ards_debug.idle_ticks);
            extern uint32_t g_ards_prep_ticks;
            extern uint8_t g_ards_prep_flags;
            if (g_ards_debug.frames < 8192) {
                g_ards_frametime[g_ards_debug.frames] = busy > 0xffff ? 0xffff : (uint16_t)busy;
                g_ards_frametime[8192 + g_ards_debug.frames] = (uint16_t)((g_ards_prep_ticks >> 4 > 0xff ? 0xff : g_ards_prep_ticks >> 4) << 8 | g_ards_prep_flags);
            }
            g_ards_prep_ticks = 0;
            g_ards_prep_flags = 0;
        }
#endif
        ArdsStats_Frame((ArdsClock() - g_ards_debug.clock) - (g_ards_idle_ticks - g_ards_debug.idle_ticks));
        g_ards_debug.idle_ticks = g_ards_idle_ticks;
        g_ards_debug.clock = ArdsClock();
        g_ards_debug.frames++;
#ifdef ARDS_PROFILE_FROM  // test builds: profile a later window instead of boot
        if (g_ards_debug.frames == ARDS_PROFILE_FROM) ArdsProfile_Start();
#endif
#if defined(ARDS_STOP_FRAME) || defined(ARDS_REPLAY_CHECKPOINT)
#ifdef ARDS_STOP_FRAME
        if (g_ards_debug.frames == ARDS_STOP_FRAME) {
#else
        if (g_ards_debug.frames == replay_checkpoint) {
#endif
#ifdef ARDS_SPC_HIST
            { extern uint8_t g_ards_spc_ram[0x10000]; memcpy(g_ards_spc_ram, g_snes->apu->ram, 0x10000); }
#endif
            printf("\x1b[2J"); while (1) swiWaitForVBlank();
        }
#endif
#if !ARDS_STATS
        if ((g_ards_debug.frames & 63) == 0)
            printf("\x1b[4;0Hframes %lu   ", (unsigned long)g_ards_debug.frames);
#endif
    }

halt:
    while (1) swiWaitForVBlank();
}
