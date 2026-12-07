#ifndef SNESDS_RECORDS_H
#define SNESDS_RECORDS_H

#include <stdio.h>
#include "snesrecomp/game/cpu.h"

enum { SNESDS_RECORD_PAGE_BYTES = 4096 };

typedef struct {
    unsigned page, last, users;
} SnesDsRecordSlot;

typedef struct {
    const char *path;
    uint8 *data;
    unsigned file_bytes, hot_bytes, slot_count;
    SnesDsRecordSlot *slots;
    uint8 *page_slot;
    unsigned *loads;
    FILE *file;
    unsigned clock;
} SnesDsRecords;

/* The packer puts the offset in bits 0–19 and record length in bits 20–31.
 * Keep the selected page pinned for the duration of the executor call. */
void SnesDs_RunRecord(SnesDsRecords *cache, CpuState *cpu, uint32 descriptor,
                     void (*execute)(CpuState *, const uint8 *));

#endif
