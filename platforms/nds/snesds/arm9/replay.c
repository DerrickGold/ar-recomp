#include "snesds_replay.h"

#include <limits.h>
#include <stdlib.h>

_Static_assert(sizeof(SnesDsReplayFrame) == 8, "legacy replay record size");

void SnesDs_ReplayClose(SnesDsReplay *replay)
{
    if (replay->file) fclose(replay->file);
    free(replay->legacy);
    *replay = (SnesDsReplay){0};
}

bool SnesDs_ReplayActive(const SnesDsReplay *replay)
{
    return replay->file || replay->legacy;
}

static bool ReadGuestFrame(SnesDsReplay *replay, SnesDsReplayFrame *record)
{
    while (fread(record, sizeof *record, 1, replay->file) == 1) {
        if (record->frame <= replay->last) return true;
    }
    return false;
}

static bool OpenGuestFrames(SnesDsReplay *replay)
{
    SnesDsReplayFrame record;
    bool found = false;
    while (fread(&record, sizeof record, 1, replay->file) == 1) {
        if (record.frame <= UINT16_MAX) {
            replay->last = record.frame;
            found = true;
        }
    }
    if (!found || ferror(replay->file) || fseek(replay->file, 0, SEEK_SET)) return false;

    uint32_t previous = 0;
    bool ordered = true;
    while (ReadGuestFrame(replay, &record)) {
        if (record.frame < previous) {
            ordered = false;
            break;
        }
        previous = record.frame;
    }
    if (ferror(replay->file) || fseek(replay->file, 0, SEEK_SET)) return false;
    if (ordered) {
        replay->next_valid = ReadGuestFrame(replay, &replay->next);
        return replay->next_valid;
    }

    /* The last edit of a frame wins in legacy recordings that revisit frames. */
    replay->legacy = calloc(replay->last + 1u, sizeof *replay->legacy);
    if (!replay->legacy) return false;
    while (ReadGuestFrame(replay, &record))
        replay->legacy[record.frame] = record.pad;
    const bool valid = !ferror(replay->file);
    fclose(replay->file);
    replay->file = NULL;
    return valid;
}

bool SnesDs_ReplayOpen(SnesDsReplay *replay, const char *path, SnesDsReplayMode mode)
{
    SnesDs_ReplayClose(replay);
    replay->mode = mode;
    replay->file = fopen(path, "rb");
    if (!replay->file) return false;
    if (mode == SNESDS_REPLAY_DENSE || OpenGuestFrames(replay)) return true;
    SnesDs_ReplayClose(replay);
    return false;
}

static uint32_t GuestPad(SnesDsReplay *replay, uint32_t frame)
{
    if (replay->legacy) return replay->legacy[frame];
    if (replay->current_valid && replay->current.frame == frame) return replay->current.pad;
    if (replay->current_valid && replay->current.frame > frame) {
        replay->next_valid = fseek(replay->file, 0, SEEK_SET) == 0 &&
            ReadGuestFrame(replay, &replay->next);
    }
    uint32_t pad = 0;
    while (replay->next_valid && replay->next.frame <= frame) {
        if (replay->next.frame == frame) pad = replay->next.pad;
        replay->next_valid = ReadGuestFrame(replay, &replay->next);
    }
    replay->current = (SnesDsReplayFrame){frame, pad};
    replay->current_valid = true;
    return pad;
}

uint32_t SnesDs_ReplayPad(SnesDsReplay *replay, uint32_t frame, uint32_t live_pad)
{
    if (!SnesDs_ReplayActive(replay)) return live_pad;
    if (replay->mode == SNESDS_REPLAY_GUEST_FRAME)
        return frame <= replay->last ? GuestPad(replay, frame) : live_pad;

    SnesDsReplayFrame record;
    if (
#if LONG_MAX <= UINT32_MAX
        frame <= LONG_MAX / sizeof record &&
#endif
        (frame == replay->next_index || fseek(replay->file, (long)(frame * sizeof record), SEEK_SET) == 0) &&
        fread(&record, sizeof record, 1, replay->file) == 1 && record.frame == frame) {
        replay->next_index = frame + 1u;
        return record.pad;
    }
    SnesDs_ReplayClose(replay);
    return live_pad;
}
