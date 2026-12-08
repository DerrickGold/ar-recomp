#ifndef SNESRECOMP_APU_PACKETS_H
#define SNESRECOMP_APU_PACKETS_H

#include <stdbool.h>
#include <stdint.h>

enum { SR_APU_PACKET_WORDS = 32, SR_APU_PACKET_PHASE_BITS = 51 };
#define SR_APU_PACKET_PHASE_UNIT (UINT64_C(1) << SR_APU_PACKET_PHASE_BITS)

/* Each packet waits for port 0 to echo its current token, then writes a
 * 16-bit payload to ports 2 and 1, followed by the incremented token to 0. */
typedef struct SrApuPacketRequest {
    uint64_t sample_clock, port_clock, last_target[3];
    uint64_t phase_after_first, phase_step;
    uint32_t first_cycles, dsp_slot, count, token;
    uint32_t valid_mask, last_values, minimum_dwell, maximum_lead;
    uint16_t words[SR_APU_PACKET_WORDS];
} SrApuPacketRequest;

typedef struct SrApuPacketTiming {
    uint64_t target[3];
    uint32_t data_cycle, token_cycle, polls;
} SrApuPacketTiming;

typedef struct SrApuPacketReply {
    uint64_t phase;
    uint32_t count, tail_polls, elapsed_cycles, last_reply;
    SrApuPacketTiming packets[SR_APU_PACKET_WORDS];
} SrApuPacketReply;

static inline uint64_t sr_apu_port_deadline(uint64_t sample, uint64_t clock,
                                           uint64_t previous, bool hold,
                                           uint32_t dwell, uint32_t lead) {
    const uint64_t target = clock > sample ? clock : sample;
    if (!hold || target >= previous + dwell) return target;
    const uint64_t floor = previous + dwell;
    const uint64_t ceiling = sample + lead;
    return floor < ceiling ? floor : ceiling;
}

#endif
