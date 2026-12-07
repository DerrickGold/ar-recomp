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
#define SNESRECOMP_EDGE_DIGEST_BUFFER_BYTES 256
#define SNESRECOMP_EXTERNAL_SPC_PC_HISTOGRAM 1

/* The ARM7 drives the audio output and receives individually timed writes. */
#define SNESRECOMP_BATCH_APU_POLLS 0
#define SNESRECOMP_LOCAL_DSP 0

#include "snesrecomp/runtime_config.h"

#endif
