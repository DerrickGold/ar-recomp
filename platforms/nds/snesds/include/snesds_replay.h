#ifndef SNESDS_REPLAY_H
#define SNESDS_REPLAY_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef enum SnesDsReplayMode {
    SNESDS_REPLAY_DENSE,
    SNESDS_REPLAY_GUEST_FRAME,
} SnesDsReplayMode;

typedef struct SnesDsReplayFrame {
    uint32_t frame, pad;
} SnesDsReplayFrame;

typedef struct SnesDsReplay {
    FILE *file;
    uint32_t *legacy;
    SnesDsReplayMode mode;
    uint32_t last, next_index;
    SnesDsReplayFrame next, current;
    bool next_valid, current_valid;
} SnesDsReplay;

/* Zero-initialize the replay before its first open. */
bool SnesDs_ReplayOpen(SnesDsReplay *replay, const char *path, SnesDsReplayMode mode);
void SnesDs_ReplayClose(SnesDsReplay *replay);
bool SnesDs_ReplayActive(const SnesDsReplay *replay);
uint32_t SnesDs_ReplayPad(SnesDsReplay *replay, uint32_t frame, uint32_t live_pad);

#endif
