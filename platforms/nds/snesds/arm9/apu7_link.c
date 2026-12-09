// ARM9 side of the ARM7 audio: forwards what the real APU would see (cycles run, CPU port
// writes, uploads, resets) to the ARM7 through the shared ring (snesds/include/ards_shared.h).
// Policy-based replies use the staged event stream once per SNES frame. Live replies
// publish pending events before reading the ARM7 output latches.
#include <nds.h>
#include <stdlib.h>
#include <string.h>

#include "ards_shared.h"
#include "snes/apu.h"
#include "snesrecomp/platform_hooks.h"
#include "snesrecomp/spc_upload.h"
#if ARDS_CHUNK_APU_TRANSFERS
#include "snesrecomp/apu_packets.h"
#endif

// 32 KB: a full frame of RUN/PORT traffic is a few hundred words; uploads come in 16 KB
// chunks (4098 words each) and flush to the ring as the stage fills.
#define STAGE_WORDS (8u * 1024u)
static uint32_t s_stage[STAGE_WORDS];
static uint32_t s_n, s_last_run = UINT32_MAX;
static bool s_on;
uint32_t g_ards_apu7_stalls;  // flushes that waited for ring space
uint32_t g_ards_apu7_ring_peak;  // peak published queue depth, in words

static ArdsShared *Sh(void) { return (ArdsShared *)ARDS_SHARED_ARM9; }

void ArdsApu7_Init(bool live_ports)
{
#if ARDS_ARM7_PCM_VRAM
    // The ARM7's sample cache: VRAM C at 0x06000000 and D at 0x06020000 on its bus.
    vramSetBankC(VRAM_C_ARM7_0x06000000);
    vramSetBankD(VRAM_D_ARM7_0x06020000);
#endif
    ArdsShared *sh = Sh();
    memset(sh, 0, sizeof *sh);
    sh->spc_live_ports = live_ports;
    sh->magic = ARDS_SHARED_MAGIC;
    DC_FlushRange(sh, sizeof *sh);
    s_on = true;
}

void ArdsApu7_Flush(void)
{
    if (!s_on || s_n == 0) return;
    ArdsShared *sh = Sh();
    volatile uint32_t *ring = (volatile uint32_t *)(ARDS_SHARED_ARM9 + ARDS_RING_OFFSET);
    uint32_t w = sh->ring_write;
    uint32_t pending;
    for (;;) {  // wait for room (the ARM7 empties the ring every vblank)
        DC_InvalidateRange((void *)&sh->ring_read, 32);
        pending = w - sh->ring_read;
        if (ARDS_RING_WORDS - pending > s_n) break;
        ++g_ards_apu7_stalls;
        swiDelay(2000);
    }
    if (pending + s_n > g_ards_apu7_ring_peak) g_ards_apu7_ring_peak = pending + s_n;
    const uint32_t start = w & (ARDS_RING_WORDS - 1u);
    const uint32_t first = s_n < ARDS_RING_WORDS - start ? s_n : ARDS_RING_WORDS - start;
    memcpy((void *)(ring + start), s_stage, first * 4u);
    DC_FlushRange((void *)(ring + start), first * 4u);
    if (first < s_n) {
        memcpy((void *)ring, s_stage + first, (s_n - first) * 4u);
        DC_FlushRange((void *)ring, (s_n - first) * 4u);
    }
    sh->ring_write = w + s_n;
    DC_FlushRange(sh, 32);
    s_n = 0;
    s_last_run = UINT32_MAX;
}

static uint32_t *Reserve(uint32_t words)
{
    if (s_n + words > STAGE_WORDS) ArdsApu7_Flush();
    uint32_t *p = s_stage + s_n;
    s_n += words;
    return p;
}

static void ArdsApu7_Run(uint32_t cycles)
{
    if (!s_on || cycles == 0) return;
    if (s_n != 0 && s_last_run == s_n - 1u && (s_stage[s_last_run] & 0x0fffffffu) + cycles < 0x0fffffffu) {
        s_stage[s_last_run] += cycles;
        return;
    }
    uint32_t *p = Reserve(1);
    *p = (uint32_t)ARDS_MSG_RUN << 28 | cycles;
    s_last_run = s_n - 1u;
}

static void ArdsApu7_Port(uint8_t port, uint8_t value, uint64_t target_sample)
{
    if (!s_on) return;
    uint32_t *p = Reserve(3);
    p[0] = (uint32_t)ARDS_MSG_PORT << 28 | (uint32_t)(port & 3u) << 8 | value;
    p[1] = (uint32_t)target_sample;
    p[2] = (uint32_t)(target_sample >> 32);
}

static void ArdsApu7_Reset(void)
{
    if (!s_on) return;
    *Reserve(1) = (uint32_t)ARDS_MSG_RESET << 28;
}

// After an upload wrote ARAM (apu->ramWritten marks the bytes, apu->auditWritesEnabled is
// set at startup): send the written runs, then the control the runtime applies next.
static void ArdsApu7_Upload(Apu *apu, const SrSpcUploadContext *up)
{
    if (!s_on) return;
    for (uint32_t a = 0; a < 0x10000u;) {
        if (!(apu->ramWritten[a >> 3] & (1u << (a & 7u)))) {
            a = (apu->ramWritten[a >> 3] == 0 && (a & 7u) == 0) ? a + 8u : a + 1u;
            continue;
        }
        uint32_t e = a;
        while (e < 0x10000u) {
            const uint8_t bits = apu->ramWritten[e >> 3];
            if (bits == 0xffu) e = (e | 7u) + 1u;
            else if (bits & (1u << (e & 7u))) ++e;
            else break;
        }
        for (uint32_t s = a; s < e;) {  // chunks that fit the stage
            const uint32_t len = e - s < 16384u ? e - s : 16384u;
            uint32_t *p = Reserve(2 + ((len + 3u) >> 2));
            p[0] = (uint32_t)ARDS_MSG_DATA << 28 | s;
            p[1] = len;
            memset(p + 2, 0, ((len + 3u) >> 2) * 4u);
            memcpy(p + 2, apu->ram + s, len);
            s += len;
        }
        a = e;
    }
    memset(apu->ramWritten, 0, sizeof apu->ramWritten);
    const unsigned n = up->stop_pc_count <= SR_SPC_UPLOAD_STOP_PC_MAX ? up->stop_pc_count : 0u;
    uint32_t *p = Reserve(3 + n);
    p[0] = (uint32_t)ARDS_MSG_UPLOAD << 28 | n << 8 | (up->control_flags & 3u);
    p[1] = up->entry_point | (uint32_t)up->requested_pc << 16;
    p[2] = up->max_cycles;
    for (unsigned i = 0; i < n; ++i) p[3 + i] = up->stop_pc[i];
}

// The runner's compare_exchange_spc_pc (a game resuming a resident uploader in ARAM):
// the ARM7 holds the request until its SPC700 matches, so report it as written here.
static void ArdsApu7_PcSwap(uint16_t low, uint16_t high, uint16_t replacement, uint16_t aram_address,
                     const uint8_t *aram, uint32_t count)
{
    if (!s_on) return;
    uint32_t *p = Reserve(3 + ((count + 3u) >> 2));
    p[0] = (uint32_t)ARDS_MSG_PCSWAP << 28 | (count & 0xffu);
    p[1] = low | (uint32_t)high << 16;
    p[2] = replacement | (uint32_t)aram_address << 16;
    memset(p + 3, 0, ((count + 3u) >> 2) * 4u);
    memcpy(p + 3, aram, count);
}

// Either an ARM9 reply policy or a synchronous ARM7 reply completes this backend.
static SrApuBackend s_backend = {
    .run = ArdsApu7_Run,
    .port_deliver = ArdsApu7_Port,
    .reset = ArdsApu7_Reset,
    .upload = ArdsApu7_Upload,
    .pc_swap = ArdsApu7_PcSwap,
};

uint32_t g_ards_apu7_live_reads;
uint32_t g_ards_apu7_live_writes_acknowledged;

static ArdsShared *Sync(void)
{
    ArdsApu7_Flush();
    ArdsShared *sh = Sh();
    const uint32_t target = sh->ring_write;
    for (unsigned tries = 0; tries < 1048576u; ++tries) {
        DC_InvalidateRange((void *)&sh->ring_read, sizeof(*sh) - 32u);
        if (sh->ring_read == target) return sh;
        swiDelay(2);
    }
    abort();
}

static void ReadPorts(Apu *apu, uint8_t mask)
{
    const uint32_t ports = Sync()->spc_ports;
    for (unsigned port = 0; port < 4; ++port)
        if (mask & (1u << port)) apu->outPorts[port] = (uint8_t)(ports >> (port * 8u));
    ++g_ards_apu7_live_reads;
    *Reserve(1) = (uint32_t)ARDS_MSG_OBSERVE << 28 | mask;
}

static bool PortAcknowledged(uint8_t port)
{
    if (!(Sync()->spc_ack_mask & (1u << port))) return false;
    ++g_ards_apu7_live_writes_acknowledged;
    return true;
}

#if ARDS_BATCH_APU_POLLS
uint32_t g_ards_apu7_poll_batches;
uint32_t g_ards_apu7_batched_reads;

static unsigned PollPorts(Apu *apu, unsigned port, unsigned width,
                          uint16_t token, uint32_t long_polls)
{
    uint32_t *command = Reserve(2);
    command[0] = (uint32_t)ARDS_MSG_POLL << 28 | (width == 2u ? 1u << 18 : 0u) |
                 port << 16 | token;
    command[1] = long_polls;
    const ArdsShared *sh = Sync();
    const uint32_t ports = sh->spc_ports;
    for (unsigned i = port; i < port + width; ++i) apu->outPorts[i] = ports >> (i * 8u);
    ++g_ards_apu7_poll_batches;
    g_ards_apu7_batched_reads += sh->spc_poll_count;
    return sh->spc_poll_count;
}
#endif

#if ARDS_CHUNK_APU_TRANSFERS
_Static_assert(ARDS_PACKET_REQUEST_OFFSET + sizeof(SrApuPacketRequest) <= ARDS_PACKET_REPLY_OFFSET,
               "packet request must not overlap reply");
_Static_assert(ARDS_PACKET_REPLY_OFFSET + sizeof(SrApuPacketReply) <= ARDS_RING_OFFSET,
               "packet reply must fit the shared header");
uint32_t g_ards_apu7_packet_chunks, g_ards_apu7_packet_words, g_ards_apu7_packet_polls;

static void TransferPackets(const SrApuPacketRequest *request, SrApuPacketReply *reply)
{
    SrApuPacketRequest *shared_request = (SrApuPacketRequest *)(ARDS_SHARED_ARM9 + ARDS_PACKET_REQUEST_OFFSET);
    const SrApuPacketReply *shared_reply = (const SrApuPacketReply *)(ARDS_SHARED_ARM9 + ARDS_PACKET_REPLY_OFFSET);
    *shared_request = *request;
    DC_FlushRange(shared_request, sizeof(*shared_request));
    *Reserve(1) = (uint32_t)ARDS_MSG_PACKETS << 28;
    Sync();
    DC_InvalidateRange((void *)shared_reply, sizeof(*shared_reply));
    *reply = *shared_reply;
    ++g_ards_apu7_packet_chunks;
    g_ards_apu7_packet_words += reply->count;
    g_ards_apu7_packet_polls += reply->tail_polls;
    for (unsigned i = 0; i < reply->count; ++i)
        g_ards_apu7_packet_polls += reply->packets[i].polls;
}
#endif

void ArdsApu7_SetLivePorts(void)
{
    s_backend.port_write = NULL;
    s_backend.read_ports = ReadPorts;
    s_backend.port_acknowledged = PortAcknowledged;
#if ARDS_BATCH_APU_POLLS
    s_backend.poll_ports = PollPorts;
#endif
#if ARDS_CHUNK_APU_TRANSFERS
    s_backend.transfer_packets = TransferPackets;
#endif
    g_sr_apu_backend = &s_backend;
}

void ArdsApu7_SetPolicy(void (*policy)(Apu *, uint8_t, uint8_t))
{
    s_backend.port_write = policy;
    s_backend.read_ports = NULL;
    s_backend.port_acknowledged = NULL;
    s_backend.poll_ports = NULL;
    s_backend.transfer_packets = NULL;
    g_sr_apu_backend = policy ? &s_backend : NULL;
}
