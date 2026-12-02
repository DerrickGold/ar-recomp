/**
 * @file sample_replacement.h
 * @brief Host-side replacement samples for original DSP voices.
 * @ingroup sr_runner_audio
 */
#ifndef SNESRECOMP_RUNNER_SAMPLE_REPLACEMENT_H
#define SNESRECOMP_RUNNER_SAMPLE_REPLACEMENT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Voice buses a replacement may apply to; matches the DSP bus labels. */
#define SR_SAMPLE_REPLACEMENT_BUS_UNCLASSIFIED UINT8_C(0x01)
#define SR_SAMPLE_REPLACEMENT_BUS_MUSIC UINT8_C(0x02)
#define SR_SAMPLE_REPLACEMENT_BUS_SFX UINT8_C(0x04)
#define SR_SAMPLE_REPLACEMENT_BUS_ALL UINT8_C(0x07)

#define SR_SAMPLE_REPLACEMENT_INTERPOLATION_CUBIC UINT8_C(0)
#define SR_SAMPLE_REPLACEMENT_INTERPOLATION_GAUSSIAN UINT8_C(1)

#define SR_SAMPLE_REPLACEMENT_MAX_ENTRIES UINT32_C(256)

/**
 * One replacement. When a voice starts a sample whose identity matches, the
 * DSP mixes these frames in place of the original sample. The original keeps
 * decoding, so every register the SPC program can read is unchanged; the
 * voice's own envelope, volumes, pitch and echo send apply to the
 * replacement.
 *
 * `identity` is FNV-1a 64 over the original BRR bytes from the start address
 * through the first end block, followed by the 16-bit little-endian loop
 * offset from the start address (0xFFFF when the end block does not loop).
 */
typedef struct SrSampleReplacement {
    uint64_t identity;
    /** Mono 16-bit PCM. Full scale plays at the level of a full-scale
     * original sample. Caller-owned; must outlive the configuration. */
    const int16_t *frames;
    uint32_t frame_count;
    /** Loop points in frames. `loop_end == 0` plays once, then silence. */
    uint32_t loop_start;
    uint32_t loop_end;
    uint8_t bus_mask;
    uint8_t interpolation;
    uint8_t reserved[2];
    /** Frames advanced per original sample at pitch 0x1000, 32.32 fixed. */
    uint64_t step_q32;
} SrSampleReplacement;

typedef struct SrSampleReplacementSet {
    uint32_t struct_size;
    /** Zero clears the configuration. */
    uint32_t count;
    const SrSampleReplacement *entries;
} SrSampleReplacementSet;

#define SR_SAMPLE_REPLACEMENT_SET_SIZE                                   \
    ((uint32_t)(offsetof(SrSampleReplacementSet, entries) +              \
                sizeof(((SrSampleReplacementSet *)0)->entries)))

#ifdef __cplusplus
}
#endif

#endif
