// SPC700 + APU I/O on the ARM7 (built as ARM code; all data in IWRAM).
//
// The interpreter is spc7_core.inc: the shared interpreter's semantics (snes/spc.c,
// checked instruction by instruction by snesds/tools/spc7_lockstep.sh) in a form a 33 MHz ARMv4
// can afford. The shared one through SPC_HOST_ACCESSORS cost 166% of the ARM7. Around it,
// this file replays the ARM9's APU event ring (snesds/include/ards_shared.h) with the same
// timing rules as apu.c's apu_cycle:
//   - the first opcode after reset runs at cycle 7; each opcode runs at the cycle its
//     predecessor's cycle count ends on;
//   - an opcode at cycle t sees timer ticks of cycles < t (stage 1 ticks every 128 cycles,
//     16 for timer 2, from cycle 0) and port writes drained on a sample boundary before t;
//   - uploads write their bytes, clear the ports and the port queue, and on the first
//     upload jump to the entry point, then run until a stop PC (common_rtl.c).
// Live-port mode publishes the real output latches and tracks acknowledged writes.
#include <nds.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "ards_shared.h"
#if ARDS_CHUNK_APU_TRANSFERS
#include "snesrecomp/apu_packets.h"
#endif
#include "spc7.h"

static uint8_t s_ram[0x10000] __attribute__((aligned(4)));
static uint8_t s_hidden[0x40];       // ARAM under the boot ROM while it is visible
static bool s_rom_readable;
static uint8_t s_dsp[0x80], s_dsp_adr;
static uint8_t s_in[6], s_out[4];
static bool s_live_ports;
// A read joins open transactions. A same-port echo closes one and the host's
// read acknowledges the participating latches. New input revokes old evidence.
static uint8_t s_port_reads, s_port_ack, s_port_transactions[4], s_port_echoes[4];

static void ForgetPort(unsigned port)
{
    const uint8_t keep = (uint8_t)~(1u << port);
    s_port_reads &= keep;
    s_port_ack &= keep;
    s_port_transactions[port] = 0;
    for (unsigned p = 0; p < 4; ++p) {
        s_port_transactions[p] &= keep;
        s_port_echoes[p] &= keep;
    }
}

static void ResetPortEvidence(void)
{
    s_port_reads = s_port_ack = 0;
    memset(s_port_transactions, 0, sizeof s_port_transactions);
    memset(s_port_echoes, 0, sizeof s_port_echoes);
}

static void ObservePorts(unsigned mask)
{
    for (unsigned p = 0; p < 4; ++p) {
        if (mask & (1u << p)) {
            s_port_ack |= s_port_echoes[p];
            s_port_echoes[p] = 0;
        }
    }
}

typedef struct { uint8_t divider, target, counter; bool enabled; } Timer7;
static Timer7 s_timer[3];
static uint64_t s_timer_sync;        // timer ticks done for cycles < s_timer_sync
static uint64_t s_t;                 // cycle of the opcode being run (also in spc7_core.inc)
static uint64_t s_now;               // cycles run so far (all cycles < s_now are done)
static bool s_sample_data_pending;
static uint64_t s_next_op;           // cycle of the next opcode

typedef struct { uint64_t visible_after; uint8_t port, val; } PortWrite7;
#define PORTQ 32u  // apu.c has 128; games keep a few pending; tunable: an overflow applies the oldest
static PortWrite7 s_q[PORTQ];
static uint32_t s_qh, s_qt;

// Boot ROM: copied from apu.c k_recomp_boot_rom (original firmware, not a Nintendo dump).
static const uint8_t k_boot[0x40] = {
    0xcd,0xef,0xbd,0x20,0xe8,0x00,0xc6,0x1d,0xd0,0xfc,0xc6,0x8f,0xaa,0xf4,0x8f,0xbb,
    0xf5,0xe8,0xcc,0x2e,0xf4,0xfd,0xba,0xf6,0xda,0x00,0xe4,0xf4,0xc4,0xf4,0xe4,0xf5,
    0xf0,0x19,0x8d,0x00,0xe4,0xf4,0xd0,0xfc,0xe4,0xf5,0xd7,0x00,0xcb,0xf4,0xfc,0xd0,
    0x02,0xab,0x01,0x7e,0xf4,0xf0,0xf1,0x10,0xfa,0x2f,0xdb,0x1f,0x00,0x00,0xc0,0xff,
};

ARM7_COLD static void SetRomReadable(bool on)
{
    if (on == s_rom_readable) return;
    if (on) { memcpy(s_hidden, s_ram + 0xffc0, 0x40); memcpy(s_ram + 0xffc0, k_boot, 0x40); }
    else memcpy(s_ram + 0xffc0, s_hidden, 0x40);
    s_rom_readable = on;
}

static void TimerTicks(Timer7 *t, uint32_t k)
{
    while (k != 0) {
        const uint8_t need = (uint8_t)(t->target - t->divider);
        const uint32_t d = need ? need : 256u;
        if (k < d) { t->divider = (uint8_t)(t->divider + k); return; }
        k -= d;
        t->divider = 0;
        t->counter = (uint8_t)((t->counter + 1u) & 15u);
    }
}

static void SyncTimers(uint64_t t)
{
    const uint64_t a = s_timer_sync;
    if (t <= a) return;
    const uint32_t k01 = (uint32_t)(((t + 127u) >> 7) - ((a + 127u) >> 7));
    const uint32_t k2 = (uint32_t)(((t + 15u) >> 4) - ((a + 15u) >> 4));
    if (s_timer[0].enabled) TimerTicks(&s_timer[0], k01);
    if (s_timer[1].enabled) TimerTicks(&s_timer[1], k01);
    if (s_timer[2].enabled) TimerTicks(&s_timer[2], k2);
    s_timer_sync = t;
}

static void ApplyPort(const PortWrite7 *w)
{
    const unsigned port = w->port & 3u;
    if (s_live_ports && s_in[port] != w->val) ForgetPort(port);
    s_in[port] = w->val;
}

static void DrainPorts(uint64_t t)
{
    while (s_qh != s_qt && s_q[s_qh & (PORTQ - 1u)].visible_after < t) {
        ApplyPort(&s_q[s_qh & (PORTQ - 1u)]);
        ++s_qh;
    }
}

static uint8_t IoRead(uint16_t a)
{
    switch (a) {
    case 0xf2: return s_dsp_adr;
    case 0xf3: return Dsp7_Read((uint8_t)(s_dsp_adr & 0x7fu));
    case 0xf4: case 0xf5: case 0xf6: case 0xf7:
        if (s_live_ports) {
            const uint8_t bit = (uint8_t)(1u << (a - 0xf4u));
            s_port_reads |= bit;
            for (unsigned p = 0; p < 4; ++p)
                if (s_port_reads & (1u << p)) s_port_transactions[p] |= bit;
        }
        return s_in[a - 0xf4u];
    case 0xf8: case 0xf9: return s_in[a - 0xf4u];
    case 0xfd: case 0xfe: case 0xff: {
        SyncTimers(s_t);
        Timer7 *t = &s_timer[a - 0xfdu];
        const uint8_t v = t->counter;
        t->counter = 0;
        return v;
    }
    default: return 0;  // f0, f1, fa-fc read as 0
    }
}

static void IoWrite(uint16_t a, uint8_t v)
{
    switch (a) {
    case 0xf1:
        SyncTimers(s_t);
        for (unsigned i = 0; i < 3u; ++i) {
            const bool on = (v & (1u << i)) != 0;
            if (!s_timer[i].enabled && on) { s_timer[i].divider = 0; s_timer[i].counter = 0; }
            s_timer[i].enabled = on;
        }
        if (v & 0x10u) {
            s_in[0] = 0; s_in[1] = 0;
            if (s_live_ports) { ForgetPort(0); ForgetPort(1); }
        }
        if (v & 0x20u) {
            s_in[2] = 0; s_in[3] = 0;
            if (s_live_ports) { ForgetPort(2); ForgetPort(3); }
        }
        s_ram[0xf1] = v;
        SetRomReadable((v & 0x80u) != 0);
        return;
    case 0xf2: s_dsp_adr = v; break;
    case 0xf3: if (s_dsp_adr < 0x80u) { s_dsp[s_dsp_adr] = v; Dsp7_Write(s_dsp_adr, v, s_t); } break;
    case 0xf4: case 0xf5: case 0xf6: case 0xf7: {
        const unsigned port = a - 0xf4u;
        s_out[port] = v;
        if (s_live_ports) {
            const uint8_t bit = (uint8_t)(s_port_reads & (1u << port));
            s_port_echoes[port] = bit && s_in[port] == v ? s_port_transactions[port] : 0;
            s_port_transactions[port] = bit;
        }
        break;
    }
    case 0xf8: case 0xf9: s_in[a - 0xf4u] = v; break;
    case 0xfa: case 0xfb: case 0xfc: SyncTimers(s_t); s_timer[a - 0xfau].target = v; break;
    default: break;
    }
    s_ram[a] = v;
}

uint8_t Spc7_DspReg(uint8_t reg) { return s_dsp[reg & 0x7fu]; }
void Spc7_SetDspReg(uint8_t reg, uint8_t v) { s_dsp[reg & 0x7fu] = v; }
const uint8_t *Spc7_Ram(void) { return s_ram; }
uint32_t Spc7_Now(void) { return (uint32_t)s_now; }

// ---- the interpreter ---------------------------------------------------------------
static uint32_t IdleSkip(uint32_t ad, uint64_t t);
#ifndef ARDS7_NO_IDLE_SKIP
#define SPC7_IDLE_SKIP(ad, t) IdleSkip((ad), (t))
#endif
#define SPC7_RAM s_ram
#ifdef ARDS7_PROFILE  // test builds: SPC PC histogram (u16 counts would wrap: u32 per PC)
#define SPC7_COUNT_PC(p) (((volatile uint32_t *)(ARDS_SHARED_ARM7 + ARDS_DSPLOG_OFFSET))[(p) & 0xfffcu]++)
#endif
#include "spc7_core.inc"

static Cpu7 s_cpu;

// Accuracy traded for speed: the driver's `MOV r,$Fx / BEQ -4` wait for its timer is
// skipped to just after the tick that ends it (ports are not watched in that loop).
static uint32_t IdleSkip(uint32_t ad, uint64_t t)
{
    const Timer7 *tm = &s_timer[ad - 0xfdu];
    if (!tm->enabled) return 0;
#ifdef ARDS7_PROFILE
    ((ArdsShared *)ARDS_SHARED_ARM7)->idle_skips++;  // test builds
#endif
    const uint32_t shift = ad == 0xffu ? 4u : 7u;
    const uint8_t need = (uint8_t)(tm->target - tm->divider);
    const uint64_t d = need ? need : 256u;
    const uint64_t first = ((t + (1u << shift) - 1u) >> shift) << shift;  // next stage-1 tick
    return (uint32_t)(first + ((d - 1u) << shift) + 1u - t);
}

// A held compare_exchange_spc_pc (ARDS_MSG_PCSWAP): applied once the PC is in range and
// the ARAM bytes match, checked between slices of at most 256 cycles while it is held.
static struct { bool on; uint16_t low, high, repl, addr; uint8_t n, bytes[16]; } s_swap;

static void TrySwap(void)
{
    if (s_cpu.pc < s_swap.low || s_cpu.pc > s_swap.high) return;
    for (unsigned i = 0; i < s_swap.n; ++i)
        if (s_ram[(uint16_t)(s_swap.addr + i)] != s_swap.bytes[i]) return;
    s_cpu.pc = s_swap.repl;
    s_swap.on = false;
}

static void RunTo(uint64_t end)
{
    while (s_next_op < end) {
        if (s_swap.on) { TrySwap(); }
        // Port writes become visible at the opcode that follows them, as in apu_cycle.
        if (s_qh != s_qt) DrainPorts(s_next_op);
        uint64_t stop = end;
        if (s_qh != s_qt && s_q[s_qh & (PORTQ - 1u)].visible_after < stop)
            stop = s_q[s_qh & (PORTQ - 1u)].visible_after + 1u;
        if (s_swap.on && stop - s_next_op > 256u) stop = s_next_op + 256u;
        s_next_op += Spc7f_Run(&s_cpu, s_ram, s_next_op, (uint32_t)(stop - s_next_op),
                              UINT32_MAX, NULL);
    }
    s_now = end;
}

ARM7_COLD static void Reset(void)
{
    memset(s_ram, 0, sizeof s_ram);
    s_rom_readable = false;
    SetRomReadable(true);
    memset(s_dsp, 0, sizeof s_dsp);
    s_dsp_adr = 0;
    memset(s_in, 0, sizeof s_in);
    memset(s_out, 0, sizeof s_out);
    ResetPortEvidence();
    memset(s_timer, 0, sizeof s_timer);
    s_timer_sync = s_now = s_t = 0;
    s_next_op = 7;  // apu_reset: cpuCyclesLeft = 7
    s_qh = s_qt = 0;
    s_swap.on = false;
    s_sample_data_pending = false;
    memset(&s_cpu, 0, sizeof s_cpu);
    s_cpu.zv = 1;
    s_cpu.pc = s_ram[0xfffe] | s_ram[0xffff] << 8;  // the boot ROM's reset vector
    Dsp7_Reset();
}

ARM7_COLD void Spc7_Init(void) { Reset(); }

#if ARDS_CHUNK_APU_TRANSFERS
ARM7_COLD
#endif
static void PushPort(uint8_t port, uint8_t val, uint64_t target)
{
    if (s_qt - s_qh >= PORTQ) { ApplyPort(&s_q[s_qh & (PORTQ - 1u)]); ++s_qh; }
    // Drained by the first sample boundary at or after both the target sample and now.
    uint64_t at = target << 5;
    const uint64_t now_slot = (s_now + 31u) & ~(uint64_t)31u;
    if (at < now_slot) at = now_slot;
    PortWrite7 *w = &s_q[s_qt & (PORTQ - 1u)];
    w->visible_after = at;
    w->port = port;
    w->val = val;
    ++s_qt;
}

ARM7_COLD static void Upload(uint32_t entry, uint32_t requested_pc, uint32_t max_cycles,
                             uint32_t control, const uint32_t *stops, unsigned nstops)
{
    s_qh = s_qt = 0;
    memset(s_in, 0, sizeof s_in);
    memset(s_out, 0, sizeof s_out);
    ResetPortEvidence();
    if (s_rom_readable) {  // the first upload: leave the boot ROM, jump to the entry point
        SetRomReadable(false);
        s_next_op = s_now;
        if (entry != 0) {
            s_cpu.a = s_cpu.x = s_cpu.y = 0;
            if (s_cpu.sp == 0) s_cpu.sp = 0xef;
            s_cpu.pc = (uint16_t)entry;
        }
    }
    if (control & 1u) s_cpu.pc = (uint16_t)requested_pc;  // SR_SPC_UPLOAD_CONTROL_SET_PC
    if (!(control & 2u) || nstops == 0) return;           // SR_SPC_UPLOAD_CONTROL_RUN_UNTIL_PC
    const uint64_t end = s_now + max_cycles;
    while (s_now < end && !s_cpu.stopped) {
        for (unsigned i = 0; i < nstops; ++i)
            if (s_cpu.pc == stops[i]) return;
        // PC cannot change between opcodes. Preserve the cycle immediately after
        // a matching opcode, which the one-cycle upload loop used to return.
        const uint64_t next = s_next_op > s_now ? s_next_op : s_now;
        if (nstops == 1 && !s_swap.on && next < end) {
            // The upload cleared the port queue. Run a slice with the same PC
            // boundary as the single-step path, and publish progress for the DSP.
            const uint32_t remaining = (uint32_t)(end - next);
            const uint32_t slice = remaining < 2048u ? remaining : 2048u;
            uint32_t elapsed = slice;
            s_next_op = next + Spc7f_Run(&s_cpu, s_ram, next, slice, stops[0], &elapsed);
            s_now = next + elapsed;
        } else {
            RunTo(next < end ? next + 1u : end);
        }
    }
}

// ---- the ring ------------------------------------------------------------------------
static inline uint32_t RingWord(const volatile uint32_t *ring, uint32_t i)
{
    return ring[i & (ARDS_RING_WORDS - 1u)];
}

static void DataWrite(uint16_t addr, uint8_t v)
{
    // Uploads write raw ARAM (common_rtl.c writes apu->ram), under the boot ROM too.
    if (s_rom_readable && addr >= 0xffc0u) s_hidden[addr - 0xffc0u] = v;
    else s_ram[addr] = v;
}

#if ARDS_BATCH_APU_POLLS
static unsigned PollPorts(uint32_t message, uint32_t long_polls)
{
    const unsigned port = (message >> 16) & 3u;
    const bool word = (message & (1u << 18)) != 0;
    const unsigned mask = (word ? 3u : 1u) << port;
    const uint16_t token = (uint16_t)message;
    for (unsigned count = 1; count <= 32; ++count, long_polls >>= 1) {
        RunTo(s_now + 2u + (long_polls & 1u));
        uint16_t value = s_out[port];
        if (word) value |= (uint16_t)s_out[port + 1u] << 8;
        ObservePorts(mask);
        if (value == token) return count;
    }
    return 32;
}
#endif

#if ARDS_CHUNK_APU_TRANSFERS
static bool PortConsumed(unsigned port)
{
    if (!(s_port_ack & (1u << port))) return false;
    for (uint32_t q = s_qh; q != s_qt; ++q) {
        if (s_q[q & (PORTQ - 1u)].port == port) return false;
    }
    return true;
}

ARM7_COLD static void PacketBeat(const SrApuPacketRequest *request, SrApuPacketReply *reply)
{
    uint32_t cycles;
    if (reply->elapsed_cycles == 0) {
        cycles = request->first_cycles;
        reply->phase = request->phase_after_first;
    } else {
        const uint64_t next = reply->phase + request->phase_step;
        cycles = (uint32_t)(next >> SR_APU_PACKET_PHASE_BITS);
        reply->phase = next & (SR_APU_PACKET_PHASE_UNIT - 1u);
    }
    RunTo(s_now + cycles);
    reply->elapsed_cycles += cycles;
}

ARM7_COLD static uint64_t PacketWrite(SrApuPacketRequest *state, uint64_t sample, unsigned port, uint8_t value)
{
    const unsigned shift = port * 8u;
    const bool hold = (state->valid_mask & (1u << port)) &&
        value != (uint8_t)(state->last_values >> shift) && !PortConsumed(port);
    const uint64_t target = sr_apu_port_deadline(sample, state->port_clock, state->last_target[port],
                                                 hold, state->minimum_dwell, state->maximum_lead);
    state->last_target[port] = target;
    state->port_clock = target;
    state->valid_mask |= 1u << port;
    state->last_values = (state->last_values & ~(0xffu << shift)) | ((uint32_t)value << shift);
    PushPort((uint8_t)port, value, target);
    return target;
}

ARM7_COLD static void TransferPackets(void)
{
    const SrApuPacketRequest *request =
        (const SrApuPacketRequest *)(ARDS_SHARED_ARM7 + ARDS_PACKET_REQUEST_OFFSET);
    SrApuPacketReply *reply = (SrApuPacketReply *)(ARDS_SHARED_ARM7 + ARDS_PACKET_REPLY_OFFSET);
    SrApuPacketRequest state = *request;
    uint8_t token = (uint8_t)request->token;
    reply->count = reply->tail_polls = reply->elapsed_cycles = 0;
    for (unsigned i = 0; i < request->count; ++i) {
        unsigned polls = 0;
        do {
            PacketBeat(request, reply);
            reply->last_reply = s_out[0];
            ObservePorts(1u);
            ++polls;
        } while (reply->last_reply != token && polls < 256u);
        if (reply->last_reply != token) {
            reply->tail_polls = polls;
            break;
        }

        SrApuPacketTiming *timing = &reply->packets[i];
        timing->polls = polls;
        PacketBeat(request, reply);
        timing->data_cycle = reply->elapsed_cycles;
        const uint64_t sample = request->sample_clock + ((request->dsp_slot + reply->elapsed_cycles) >> 5);
        const uint16_t value = request->words[i];
        timing->target[2] = PacketWrite(&state, sample, 2u, (uint8_t)(value >> 8));
        timing->target[1] = PacketWrite(&state, sample, 1u, (uint8_t)value);
        PacketBeat(request, reply);
        timing->token_cycle = reply->elapsed_cycles;
        const uint64_t token_sample = request->sample_clock + ((request->dsp_slot + reply->elapsed_cycles) >> 5);
        timing->target[0] = PacketWrite(&state, token_sample, 0u, ++token);
        reply->count++;
    }
}
#endif

ARM7_COLD void Spc7_Pump(void)
{
    ArdsShared *sh = (ArdsShared *)ARDS_SHARED_ARM7;
    if (sh->magic != ARDS_SHARED_MAGIC) return;
    sh->arm7_ready = 1;
    s_live_ports = sh->spc_live_ports;
    const volatile uint32_t *ring = (const volatile uint32_t *)(ARDS_SHARED_ARM7 + ARDS_RING_OFFSET);
    uint32_t r = sh->ring_read;
    const uint32_t w = sh->ring_write;
    if (r == w) return;
    const uint32_t t0 = Clock7();
    while (r != w) {
        const uint32_t m = RingWord(ring, r);
        switch (m >> 28) {
        case ARDS_MSG_RUN: RunTo(s_now + (m & 0x0fffffffu)); r += 1; break;
        case ARDS_MSG_PORT:
            PushPort((uint8_t)((m >> 8) & 3u), (uint8_t)m,
                     RingWord(ring, r + 1) | (uint64_t)RingWord(ring, r + 2) << 32);
            r += 3;
            break;
        case ARDS_MSG_RESET: Reset(); r += 1; break;
        case ARDS_MSG_DATA: {
            uint16_t addr = (uint16_t)m;
            const uint32_t len = RingWord(ring, r + 1);
            for (uint32_t i = 0; i < len; ++i)
                DataWrite((uint16_t)(addr + i), (uint8_t)(RingWord(ring, r + 2 + (i >> 2)) >> ((i & 3u) * 8u)));
            r += 2 + ((len + 3u) >> 2);
            s_sample_data_pending |= len != 0;
            break;
        }
        case ARDS_MSG_UPLOAD: {
            uint32_t stops[4];
            const unsigned n = (m >> 8) & 0xffu;
            for (unsigned i = 0; i < n && i < 4u; ++i) stops[i] = RingWord(ring, r + 3 + i);
            const uint32_t pcs = RingWord(ring, r + 1);
            if (s_sample_data_pending) {
                Dsp7_SamplesChanged();
                s_sample_data_pending = false;
            }
            Upload(pcs & 0xffffu, pcs >> 16, RingWord(ring, r + 2), m & 3u, stops, n < 4u ? n : 4u);
            r += 3 + n;
            break;
        }
        case ARDS_MSG_PCSWAP: {
            const unsigned n = m & 0xffu;
            const uint32_t w1 = RingWord(ring, r + 1), w2 = RingWord(ring, r + 2);
            s_swap.low = (uint16_t)w1; s_swap.high = (uint16_t)(w1 >> 16);
            s_swap.repl = (uint16_t)w2; s_swap.addr = (uint16_t)(w2 >> 16);
            s_swap.n = (uint8_t)(n < 16u ? n : 16u);
            for (unsigned i = 0; i < s_swap.n; ++i)
                s_swap.bytes[i] = (uint8_t)(RingWord(ring, r + 3 + (i >> 2)) >> ((i & 3u) * 8u));
            s_swap.on = true;
            TrySwap();
            r += 3 + ((n + 3u) >> 2);
            break;
        }
        case ARDS_MSG_OBSERVE: ObservePorts(m & 15u); r += 1; break;
#if ARDS_BATCH_APU_POLLS
        case ARDS_MSG_POLL:
            sh->spc_poll_count = PollPorts(m, RingWord(ring, r + 1));
            r += 2;
            break;
#endif
#if ARDS_CHUNK_APU_TRANSFERS
        case ARDS_MSG_PACKETS: TransferPackets(); r += 1; break;
#endif
        default: r = w; break;  // corrupt: drop the rest
        }
    }
    if (s_live_ports) {
        uint32_t ack = s_port_ack;
        for (uint32_t q = s_qh; q != s_qt; ++q)
            ack &= ~(1u << s_q[q & (PORTQ - 1u)].port);
        sh->spc_ack_mask = ack;
        sh->spc_ports = (uint32_t)s_out[0] | (uint32_t)s_out[1] << 8 |
                        (uint32_t)s_out[2] << 16 | (uint32_t)s_out[3] << 24;
    }
    sh->spc_cycles_lo = (uint32_t)s_now;
    sh->spc_cycles_hi = (uint32_t)(s_now >> 32);
    sh->busy_ticks += Clock7() - t0;
    __asm__ volatile("" ::: "memory");  // Publish shared replies before retiring the command.
    sh->ring_read = r;
#ifdef ARDS7_ARAMDUMP  // test builds: the ARM7's ARAM, for comparing with the ARM9's
    memcpy((void *)(ARDS_SHARED_ARM7 + ARDS_DSPLOG_OFFSET), s_ram, sizeof s_ram);
#endif
}

#ifdef ARDS7_BENCH
// Test builds: run one second of SPC time from an ARAM image at the driver's idle loop.
ARM7_COLD void Spc7_Bench(void)
{
    ArdsShared *sh = (ArdsShared *)ARDS_SHARED_ARM7;
    while (sh->bench_flag != 1) swiWaitForVBlank();
    Reset();
    memcpy(s_ram, (const void *)(ARDS_SHARED_ARM7 + ARDS_BENCH_OFFSET), 0x10000);
    s_rom_readable = (s_ram[0xf1] & 0x80u) != 0;  // the image already holds what is visible
    for (unsigned i = 0; i < 3u; ++i) {
        s_timer[i].enabled = (s_ram[0xf1] >> i) & 1u;
        s_timer[i].target = s_ram[0xfa + i];
    }
    s_cpu.pc = 0x0460; s_cpu.sp = 0xef;
    s_next_op = 0;
    const uint32_t t0 = Clock7();
    RunTo(1024000u);
    sh->bench_ticks = Clock7() - t0;
    sh->bench_cycles = (uint32_t)s_now;
    sh->bench_done = 1;
}
#endif
