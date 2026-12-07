// Test builds (-DARDS_APU_TRACE): a RAM ring of CPU<->SPC port traffic, dumped with the
// runner's --dump, to learn the sound driver's handshakes for the SPC700 HLE.
// Entry = kind | value << 8 | SNES frame << 16. kind 0x0p: SPC wrote port p (changes
// only); 0x1p: CPU wrote port p; 0x20-0x24: upload source bank/hi/lo, entry hi/lo;
// 0x30-0x33: a game sound request (stubs.c NativeAudioTrace_OnCpuRequest).
#include <stdint.h>

#include "snes/apu.h"

typedef struct {
    uint32_t magic, count;
    uint32_t e[65536];
} ArdsApuTraceRing;
ArdsApuTraceRing g_ards_apu_trace;

uint32_t g_ards_apu_trace_frame;

void ArdsApuTrace(unsigned kind, unsigned value)
{
#ifdef ARDS_APU_TRACE
    ArdsApuTraceRing *t = &g_ards_apu_trace;
    if (t->count >= 65536) return;
    t->e[t->count++] = (kind & 0xff) | (value & 0xff) << 8 | g_ards_apu_trace_frame << 16;
#else
    (void)kind; (void)value;
#endif
}

#ifdef ARDS_APU_TRACE
static uint8_t s_last_out[4] = {0xff, 0xff, 0xff, 0xff};
static void SpcPortWrite(Apu *apu, uint8_t port, uint8_t value)
{
    (void)apu;
    if (s_last_out[port & 3] == value) return;
    s_last_out[port & 3] = value;
    ArdsApuTrace(port & 3, value);
}
#endif

void ArdsApuTrace_Start(void)
{
#ifdef ARDS_APU_TRACE
    g_ards_apu_trace.magic = 0x41505554;  // 'APUT'
    g_apu_spc_port_write_trace_hook = SpcPortWrite;
#endif
}
