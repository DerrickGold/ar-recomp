#ifndef SNESDS_RUNTIME_CONFIG_H
#define SNESDS_RUNTIME_CONFIG_H

/* The ARM9 linker maps these sections to tightly coupled data memory. */
#define SNESRECOMP_HOT_BSS __attribute__((section(".sbss")))
#define SNESRECOMP_HOT_DATA __attribute__((section(".dtcm")))

#define SNESRECOMP_MINIMAL_ENTRY_DIAGNOSTICS 1
#define SNESRECOMP_MINIMAL_ACTIVATION_STACK 1
#define SNESRECOMP_COUNT_WATCHDOG_HEADERS 0
#ifndef SNESRECOMP_BLOCK_TRACE_MODE
#define SNESRECOMP_BLOCK_TRACE_MODE SNESRECOMP_BLOCK_TRACE_RING
#endif
#define SNESRECOMP_BLOCK_TRACE_CAPACITY 64
#ifndef SNESRECOMP_DISPATCH_CACHE
#define SNESRECOMP_DISPATCH_CACHE 256
#endif
/* Bank-zero bus entry points for every access the compiler can see is in bank
 * zero: faster and smaller at once (runtime_config.h). A port raises this to 2
 * for its runtime and shared compact objects, or sets 0 to compare. */
#ifndef SNESRECOMP_FAST_BUS
#define SNESRECOMP_FAST_BUS 1
#endif
#define SNESRECOMP_EDGE_DIGEST_BUFFER_BYTES 256
#define SNESRECOMP_EXTERNAL_SPC_PC_HISTOGRAM 1

/* ARM7 owns SPC timing and audio. Games can opt into remote poll helpers
 * for eligible generated loops with SNESDS_SPC_BATCHING in tools/env.sh. */
#define SNESRECOMP_BATCH_APU_POLLS 0
#ifndef SNESRECOMP_REMOTE_APU_POLLS
#define SNESRECOMP_REMOTE_APU_POLLS 0
#endif
#define SNESRECOMP_LOCAL_DSP 0

#include "snesrecomp/runtime_config.h"

#endif
