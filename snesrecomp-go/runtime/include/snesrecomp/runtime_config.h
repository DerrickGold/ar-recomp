#ifndef SNESRECOMP_RUNTIME_CONFIG_H
#define SNESRECOMP_RUNTIME_CONFIG_H

/* Defaults for the hosted runtime. Embedded builds may supply these settings
 * with compiler definitions or a forced include shared by the runtime and the
 * generated game. A port owns any linker section attributes it supplies. */
#ifndef SNESRECOMP_HOT_BSS
#define SNESRECOMP_HOT_BSS
#endif
#ifndef SNESRECOMP_HOT_DATA
#define SNESRECOMP_HOT_DATA
#endif

#ifndef SNESRECOMP_MINIMAL_ENTRY_DIAGNOSTICS
#define SNESRECOMP_MINIMAL_ENTRY_DIAGNOSTICS 0
#endif
#ifndef SNESRECOMP_MINIMAL_ACTIVATION_STACK
#define SNESRECOMP_MINIMAL_ACTIVATION_STACK 0
#endif
#ifndef SNESRECOMP_COUNT_WATCHDOG_HEADERS
#define SNESRECOMP_COUNT_WATCHDOG_HEADERS 1
#endif

/* Full records CPU state and reports execution events. Ring records only
 * block PCs. Latest keeps a single PC and leaves the history ring empty.
 * SNESRECOMP_TRACE takes precedence and enables the full path. */
#define SNESRECOMP_BLOCK_TRACE_FULL 0
#define SNESRECOMP_BLOCK_TRACE_RING 1
#define SNESRECOMP_BLOCK_TRACE_LATEST 2
#ifndef SNESRECOMP_BLOCK_TRACE_MODE
#define SNESRECOMP_BLOCK_TRACE_MODE SNESRECOMP_BLOCK_TRACE_FULL
#endif
#if SNESRECOMP_BLOCK_TRACE_MODE < SNESRECOMP_BLOCK_TRACE_FULL || \
    SNESRECOMP_BLOCK_TRACE_MODE > SNESRECOMP_BLOCK_TRACE_LATEST
#error Invalid SNESRECOMP_BLOCK_TRACE_MODE
#endif
#ifndef SNESRECOMP_BLOCK_TRACE_CAPACITY
#define SNESRECOMP_BLOCK_TRACE_CAPACITY 1024
#endif
#if SNESRECOMP_BLOCK_TRACE_CAPACITY <= 0 || \
    (SNESRECOMP_BLOCK_TRACE_CAPACITY & (SNESRECOMP_BLOCK_TRACE_CAPACITY - 1)) != 0
#error SNESRECOMP_BLOCK_TRACE_CAPACITY must be a positive power of two
#endif

/* Zero disables the direct-mapped dispatch cache. */
#ifndef SNESRECOMP_DISPATCH_CACHE
#define SNESRECOMP_DISPATCH_CACHE 0
#endif
#if SNESRECOMP_DISPATCH_CACHE < 0 || \
    (SNESRECOMP_DISPATCH_CACHE & (SNESRECOMP_DISPATCH_CACHE - 1)) != 0
#error SNESRECOMP_DISPATCH_CACHE must be zero or a positive power of two
#endif

#ifndef SNESRECOMP_BATCH_APU_POLLS
#define SNESRECOMP_BATCH_APU_POLLS 1
#endif
#ifndef SNESRECOMP_LOCAL_DSP
#define SNESRECOMP_LOCAL_DSP 1
#endif
#ifndef SNESRECOMP_EXTERNAL_SPC_PC_HISTOGRAM
#define SNESRECOMP_EXTERNAL_SPC_PC_HISTOGRAM 0
#endif
#ifndef SNESRECOMP_EDGE_DIGEST_BUFFER_BYTES
#define SNESRECOMP_EDGE_DIGEST_BUFFER_BYTES (64 * 1024)
#endif

#endif
