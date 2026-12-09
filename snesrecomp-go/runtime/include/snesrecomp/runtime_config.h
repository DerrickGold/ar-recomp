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
/* How generated code reaches memory.
 * 0: every access calls the general bus function, which works out what the
 *    address is.
 * 1: an access whose bank the compiler can see is zero (direct page, stack,
 *    absolute bank-zero operands) calls a bank-zero entry point instead. It
 *    takes one argument fewer and tries low RAM first, so the call site is
 *    smaller and the common case shorter. A 16-bit direct-page read becomes
 *    one call where it was two.
 * 2: as 1, and low RAM is read at the call site with no call at all. This
 *    grows each site, so set it for the files whose code is shared or hot
 *    rather than for everything.
 *    Stores to low RAM are inline as well in a compact shipping build, whose
 *    runtime refuses the memory-write subscriptions an inline store would
 *    not serve. Other builds keep stores on the entry points, which raise
 *    the event.
 * SNESRECOMP_FAST_BUS_HIROM_SIZE names the size of a HiROM image the build
 * keeps whole in memory (a power of two). Level 2 then reads the upper half
 * of a bank straight from the image. */
#ifndef SNESRECOMP_FAST_BUS
#define SNESRECOMP_FAST_BUS 0
#endif
#if SNESRECOMP_FAST_BUS < 0 || SNESRECOMP_FAST_BUS > 2
#error Invalid SNESRECOMP_FAST_BUS
#endif
#if defined(SNESRECOMP_FAST_BUS_HIROM_SIZE) && \
    (SNESRECOMP_FAST_BUS_HIROM_SIZE & (SNESRECOMP_FAST_BUS_HIROM_SIZE - 1))
#error SNESRECOMP_FAST_BUS_HIROM_SIZE must be a power of two
#endif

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

/* Entries in the dispatch cache, which remembers where the registry search
 * for a guest address and width ended; two to a set. Zero disables it. The
 * registry is a constant of the program, so an entry never goes stale. */
#ifndef SNESRECOMP_DISPATCH_CACHE
#define SNESRECOMP_DISPATCH_CACHE 256
#endif
#if SNESRECOMP_DISPATCH_CACHE < 0 || SNESRECOMP_DISPATCH_CACHE == 1 || \
    (SNESRECOMP_DISPATCH_CACHE & (SNESRECOMP_DISPATCH_CACHE - 1)) != 0
#error SNESRECOMP_DISPATCH_CACHE must be zero or a power of two of at least two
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
