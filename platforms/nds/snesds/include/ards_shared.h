// ARM9 <-> ARM7 shared main RAM (docs/BUILDING.md section 7, docs/PORTING.md "Audio").
// It sits in the DS's normal 0x02 window, below the ARM7 binary (0x02380000). In the 32 MB
// layout the ARM9 reaches that window at 0x0C000000 + offset.
//
// The ARM9 sends cycles, port writes and uploads in order. The ARM7 runs the SPC700
// and translates the S-DSP writes into sound. A game can either answer port reads
// with an ARM9 policy or synchronize with the ARM7 for live replies.
#ifndef ARDS_SHARED_H
#define ARDS_SHARED_H

#include <stdint.h>

#ifndef ARDS_STOCK_RAM
#define ARDS_STOCK_RAM 0
#endif

/* snesds/tools/env.sh applies the same opt-in to ARM9 and ARM7. */
#ifndef ARDS_BATCH_APU_POLLS
#define ARDS_BATCH_APU_POLLS 0
#endif
#ifndef ARDS_CHUNK_APU_TRANSFERS
#define ARDS_CHUNK_APU_TRANSFERS 0
#endif

#define ARDS_SHARED_MAGIC 0xA4D5A7E1u

#define ARDS_RING_OFFSET 0x1000u
#define ARDS_PACKET_REQUEST_OFFSET 0x100u
#define ARDS_PACKET_REPLY_OFFSET 0x200u
#if ARDS_STOCK_RAM
/* Reserve the upper end of the ARM9 region for audio, immediately below
 * the ARM7 image at 0x02380000. Keep ds_arm9_4mb.mem in sync.
 * The 256 KiB decoded-sample cache lives outside main RAM: the ARM9 maps VRAM
 * banks C and D to the ARM7 (0x06000000-0x0603FFFF), which the stock renderer
 * leaves unused. Main RAM keeps the pitch table, DSP events and echo lines. */
#define ARDS_ARM7_PCM_VRAM 1
#define ARDS_ARM7_PCM_VRAM_ADDR 0x06000000u
#if ARDS_STOCK_PACKED_IR
/* 64 KiB audio ring. Keep the DSP-private region at its original address. */
#define ARDS_SHARED_ARM7 0x0234E000u
#define ARDS_RING_WORDS (16u * 1024u)
#define ARDS_ARM7_PRIVATE_OFFSET 0x12000u
#else
#define ARDS_SHARED_ARM7 0x0233E000u
#define ARDS_RING_WORDS (32u * 1024u)
#define ARDS_ARM7_PRIVATE_OFFSET 0x22000u
#endif
#define ARDS_SHARED_ARM9 ARDS_SHARED_ARM7
/* The 256 KiB of main RAM the sample cache used to take, directly below the
 * audio area, holds a second run of ROM cache pages. The ARM9 heap ends there. */
#define ARDS_STOCK_ROM_CACHE2_SIZE (256u * 1024u)
#define ARDS_STOCK_ROM_CACHE2_ADDR (ARDS_SHARED_ARM7 - ARDS_STOCK_ROM_CACHE2_SIZE)
#define ARDS_STOCK_HEAP_END ARDS_STOCK_ROM_CACHE2_ADDR
/* The stock ARM7 image is limited to its first 64 KiB. The following
 * 64 KiB hold the ARM9's two tilemap staging buffers. Then comes the
 * 256 KiB ROM and code reservation below the retail transfer region. */
#define ARDS_STOCK_VIDEO_STAGE_ADDR 0x02390000u
#define ARDS_STOCK_VIDEO_STAGE_SIZE (64u * 1024u)
#define ARDS_STOCK_ROM_CACHE_ADDR 0x023A0000u
/* The last 16 KiB remains available to libnds and the retail transfer area. */
#if ARDS_STOCK_PACKED_IR
#if ARDS_STOCK_NATIVE_CODE_CACHE
#error Packed IR and native code paging use the same reserved memory
#endif
#define ARDS_STOCK_ROM_CACHE_SIZE (192u * 1024u)
#define ARDS_STOCK_IR_CACHE_ADDR 0x023D0000u
#define ARDS_STOCK_IR_CACHE_SIZE (128u * 1024u)
#define ARDS_STOCK_GAME_STACK_ADDR 0x023F0000u
#define ARDS_STOCK_GAME_STACK_SIZE (48u * 1024u)
#else
#define ARDS_STOCK_GAME_STACK_ADDR 0x023E0000u
#define ARDS_STOCK_GAME_STACK_SIZE (112u * 1024u)
#if ARDS_STOCK_NATIVE_CODE_CACHE
#ifndef ARDS_STOCK_NATIVE_CODE_SLOTS
#define ARDS_STOCK_NATIVE_CODE_SLOTS 2
#endif
#if ARDS_STOCK_NATIVE_CODE_SLOTS == 2
#define ARDS_STOCK_ROM_CACHE_SIZE (192u * 1024u)
#elif ARDS_STOCK_NATIVE_CODE_SLOTS == 3
#define ARDS_STOCK_ROM_CACHE_SIZE (176u * 1024u)
#elif ARDS_STOCK_NATIVE_CODE_SLOTS == 6
#define ARDS_STOCK_ROM_CACHE_SIZE (96u * 1024u)
#else
#error Stock native code paging supports two, three, or six slots
#endif
#define ARDS_STOCK_CODE_CACHE_ADDR (ARDS_STOCK_ROM_CACHE_ADDR + ARDS_STOCK_ROM_CACHE_SIZE)
#define ARDS_STOCK_CODE_CACHE_SIZE (256u * 1024u - ARDS_STOCK_ROM_CACHE_SIZE)
#else
#define ARDS_STOCK_ROM_CACHE_SIZE (256u * 1024u)
#endif
#endif
#if defined(ARDS7_PROFILE) || defined(ARDS7_DSPLOG) || defined(ARDS7_BENCH) || defined(ARDS7_ARAMDUMP)
#error ARM7 diagnostics need the larger RAM layout
#endif
#else
#define ARDS_ARM7_PCM_VRAM 0
#define ARDS_SHARED_ARM7 0x02200000u
#define ARDS_SHARED_ARM9 0x0C200000u
#define ARDS_RING_WORDS (128u * 1024u)  // 512 KB
#define ARDS_ARM7_PRIVATE_OFFSET 0xA0000u
#endif
#define ARDS_BENCH_OFFSET (ARDS_RING_OFFSET + ARDS_RING_WORDS * 4u)
#define ARDS_DSPLOG_OFFSET 0x100000u    // test builds: ARM7 S-DSP write log
#define ARDS_DSPLOG_MAX (32u * 1024u)   // entries of 2 words (256 KB)
#define ARDS_PROF7_OFFSET 0x140000u     // (below the ARM7 binary at 0x02380000) test builds: ARM7 PC samples, u32 per 4-byte bucket
#define ARDS_PROF7_BASE 0x037F8000u     // from the start of ARM7 IWRAM
#define ARDS_PROF7_BUCKETS (96u * 1024u / 4u)
#if ARDS_ARM7_PCM_VRAM
#define ARDS_ARM7_PRIVATE_SIZE 0x20000u    // ARM7: pitch table, S-DSP events and echo
#else
#define ARDS_ARM7_PRIVATE_SIZE 0x60000u    // ARM7: pitch table, S-DSP events, PCM and echo
#endif

// Ring messages (32-bit words; the top 4 bits are the kind).
enum {
    ARDS_MSG_RUN = 1,     // low 28 bits: APU cycles to run
    ARDS_MSG_PORT = 2,    // bits 8-9 port, 0-7 value; then target sample (lo, hi)
    ARDS_MSG_RESET = 3,   // apu_reset
    ARDS_MSG_DATA = 4,    // low 16 bits: ARAM address; then length; then the bytes, padded
    ARDS_MSG_UPLOAD = 5,  // bits 0-1 control flags (SET_PC, RUN_UNTIL_PC), bits 8-15 stop
                          // PC count; then entry PC | requested PC << 16, max cycles, stop PCs
    ARDS_MSG_PCSWAP = 6,  // runner compare_exchange_spc_pc, held until it matches: bits 0-7
                          // ARAM byte count; then low | high << 16, replacement | ARAM
                          // address << 16, the bytes (padded)
    ARDS_MSG_OBSERVE = 7, // low 4 bits: output latches read by the CPU
    ARDS_MSG_PACKETS = 9, // request and reply are in the shared header
    ARDS_MSG_POLL = 8,    // token in bits 0–15, port in 16–17, word flag in 18; next word: cycle bitmap
};

// The ARM9 writes only the first cache line and the ARM7 only the others, so the ARM9 can
// flush its line and invalidate the ARM7's without ever writing back stale data.
typedef struct ArdsShared {
    // ARM9 -> ARM7 (one 32-byte cache line).
    volatile uint32_t magic;       // set by the ARM9 once the header is initialised
    volatile uint32_t ring_write;  // words
    volatile uint32_t bench_flag;  // test builds: 1 = an ARAM image is at ARDS_BENCH_OFFSET
    volatile uint32_t spc_live_ports;  // request synchronous port transport
    uint32_t pad9[4];
    // ARM7 -> ARM9.
    volatile uint32_t ring_read;   // words
    volatile uint32_t arm7_ready;
    volatile uint32_t spc_cycles_lo, spc_cycles_hi;
    volatile uint32_t busy_ticks;  // ARM7 ticks (33.5 MHz / 64) spent replaying
    volatile uint32_t dsplog_len;
    volatile uint32_t bench_done, bench_ticks, bench_cycles;
    volatile uint32_t idle_skips;  // test builds (ARDS7_PROFILE)
    volatile uint32_t dsp_ticks;   // ARM7 ticks spent in the 1 kHz S-DSP tick IRQ
    volatile uint32_t spc_ports;   // packed output latches after ring replay
    volatile uint32_t spc_ack_mask; // observed transactions ready to overwrite
    volatile uint32_t spc_poll_count; // reads performed by the last POLL command
} ArdsShared;

#endif
