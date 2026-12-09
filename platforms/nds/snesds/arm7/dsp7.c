// S-DSP register writes -> DS sound channels.
//
// The SPC700 replay (spc7.c) runs a frame of SPC time in a burst, so every S-DSP write is
// queued with its SPC cycle and applied by a 1 kHz timer IRQ (Dsp7_Tick) that follows SPC
// time about two frames behind. Voice v plays on DS channel k_voice_ch[v] (1 and 3 are the echo):
//   - samples: BRR decoded once to 16-bit PCM (main RAM, or VRAM C/D in stock-RAM builds;
//     cache cleared on every upload);
//     the BRR loop point becomes the channel's repeat point;
//   - pitch -> channel timer through a reciprocal table (no division at run time);
//   - VOLL/VOLR x envelope x MVOL -> channel volume and pan;
//   - ADSR and GAIN envelopes stepped in software, 32 samples per tick;
//   - KON / KOFF / FLG reset and mute;
//   - noise voices (NON) on the PSG noise channels 14/15 at FLG's noise rate;
//   - echo on the capture units: capture 0/1 record the left/right mixer into a delay line of
//     EDL * 16 ms, which channels 1/3 play back into the mixer (so it feeds back). One level
//     sets both the audible echo and the feedback, chosen to match the S-DSP echo's energy
//     (EVOL, EFB).
// Not mapped (accuracy traded away): the echo FIR filter, EFB's sign, EON per voice (all
// voices are echoed while any is), pitch modulation, Gaussian interpolation, phase-inverted
// (negative) volumes, ENVX/OUTX/ENDX read back (they read as written).
// Test builds (ARDS7_DSPLOG) log every write as (cycle, reg << 8 | value).
#include <nds.h>
#include <string.h>

#include "ards_shared.h"
#include "spc7.h"

// ARM7-private memory (snesds/include/ards_shared.h): pitch table, event queue, PCM cache.
#define PRIV (ARDS_SHARED_ARM7 + ARDS_ARM7_PRIVATE_OFFSET)
#define PITCH_TABLE ((uint16_t *)PRIV)
#define EVENTS ((volatile uint32_t *)(PRIV + 0x8000u))
#define EVENT_MAX 8192u  // entries of 2 words
#if ARDS_ARM7_PCM_VRAM
// Stock RAM: the PCM cache is VRAM banks C and D, mapped to the ARM7 by the ARM9
// (ArdsApu7_Init) before it publishes the shared header.
#define PCM_REGION ARDS_ARM7_PCM_VRAM_ADDR
#define ECHO_REGION (PRIV + 0x18000u)
#else
#define PCM_REGION (PRIV + 0x18000u)
#define ECHO_REGION (PRIV + 0x58000u)
#endif
#define PCM_INDEX ((PcmEntry *)PCM_REGION)
#define PCM_INDEX_MAX 64u
#define PCM_BASE ((int16_t *)(PCM_REGION + 0x400u))
#define PCM_END ((int16_t *)(PCM_REGION + 0x40000u))
#define ECHO_BUF(side) ((uint32_t *)(ECHO_REGION + (side) * 0x4000u))  // 16 KB each

#define LATENCY 34133u   // SPC cycles behind the replay (two frames)
#define TICK 1024u       // SPC cycles per 1 kHz tick (32 samples)

typedef struct { uint16_t start, loop; uint32_t words, loop_words; int16_t *pcm; } PcmEntry;

typedef struct {
    int32_t env;       // 0..0x7ff
    int32_t counter;   // sample count toward the next envelope step
    uint8_t mode;      // 0 off, 1 attack, 2 decay, 3 sustain, 4 release, 5 gain
    uint8_t vol, pan;  // last written to the channel
    bool vol_dirty;
    uint8_t ch;        // DS channel
} Voice7;

static const uint8_t k_voice_ch[8] = {0, 2, 4, 5, 6, 7, 8, 9};

static Voice7 s_voice[8];
static uint8_t s_reg[128];                      // the register file as of the play clock
static volatile uint32_t s_ev_head, s_ev_tail;  // Dsp7_Write (main loop) -> Dsp7_Tick (IRQ)
static uint32_t s_play;                         // play clock (low 32 bits of SPC cycles)
static bool s_playing;
static uint32_t s_pcm_count;
static int16_t *s_pcm_next;
static bool s_echo_dirty, s_echo_on;
static uint32_t s_echo_words, s_echo_key;  // s_echo_key: the registers behind the levels
static uint8_t s_noise_next;

static const uint16_t k_rate[32] = {
    0, 2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192, 160, 128, 96, 80,
    64, 48, 40, 32, 24, 20, 16, 12, 10, 8, 6, 5, 4, 3, 2, 1,
};

ARM7_COLD void Dsp7_Reset(void)
{
    const uint16_t ime = REG_IME;  // the tick IRQ shares this state
    REG_IME = 0;
    for (unsigned c = 0; c < 16; ++c) SCHANNEL_CR(c) = 0;
    REG_SNDCAP0CNT = 0; REG_SNDCAP1CNT = 0;
    memset(s_voice, 0, sizeof s_voice);
    for (unsigned v = 0; v < 8; ++v) s_voice[v].ch = k_voice_ch[v];
    s_echo_on = s_echo_dirty = false;
    s_noise_next = 0;
    memset(s_reg, 0, sizeof s_reg);
    s_reg[0x6c] = 0xe0;  // FLG after reset: soft reset, mute, echo off
    s_ev_head = s_ev_tail = 0;
    s_playing = false;
    s_pcm_count = 0;
    s_pcm_next = PCM_BASE;
    static bool table;
    if (!table) {  // timer = 65536 - 16756991 * 4096 / (32000 * pitch), once at start-up
        for (uint32_t p = 0; p < 0x4000u; ++p) {
            const uint32_t d = p ? 2144895u / p : 65536u;
            PITCH_TABLE[p] = (uint16_t)(d >= 65536u ? 0 : 65536u - d);
        }
        table = true;
    }
    REG_IME = ime;
}

static volatile bool s_flush_pcm;

// Uploads may replace sample data: the next tick forgets the decoded PCM (voices playing
// keep their old PCM until keyed on again).
void Dsp7_SamplesChanged(void) { s_flush_pcm = true; }

ARM7_COLD static void FlushPcm(void)
{
    s_flush_pcm = false;
    s_pcm_count = 0;
    s_pcm_next = PCM_BASE;
}

uint8_t Dsp7_Read(uint8_t reg) { return Spc7_DspReg(reg); }

void Dsp7_Write(uint8_t reg, uint8_t v, uint64_t cycle)
{
#ifdef ARDS7_DSPLOG
    ArdsShared *sh = (ArdsShared *)ARDS_SHARED_ARM7;
    const uint32_t n = sh->dsplog_len;
    if (n < ARDS_DSPLOG_MAX) {
        volatile uint32_t *log = (volatile uint32_t *)(ARDS_SHARED_ARM7 + ARDS_DSPLOG_OFFSET);
        log[2 * n] = (uint32_t)cycle;
        log[2 * n + 1] = (uint32_t)reg << 8 | v;
        sh->dsplog_len = n + 1;
    }
#endif
    const uint32_t t = s_ev_tail;
    if (t - s_ev_head >= EVENT_MAX) return;  // the tick is far behind: drop
    volatile uint32_t *e = EVENTS + ((t & (EVENT_MAX - 1u)) << 1);
    e[0] = (uint32_t)cycle;
    e[1] = (uint32_t)reg << 8 | v;
    s_ev_tail = t + 1u;
}

// ---- samples -------------------------------------------------------------------------
static inline int32_t Clamp16(int32_t s) { return s > 32767 ? 32767 : s < -32768 ? -32768 : s; }

// Decodes the BRR sample at `start` (loop point `loop`) into PCM16 and caches it.
ARM7_COLD static const PcmEntry *Sample(uint16_t start, uint16_t loop)
{
    for (uint32_t i = 0; i < s_pcm_count; ++i)
        if (PCM_INDEX[i].start == start && PCM_INDEX[i].loop == loop) return &PCM_INDEX[i];
    if (s_pcm_count >= PCM_INDEX_MAX) FlushPcm();
    const uint8_t *ram = Spc7_Ram();
    int16_t *out = s_pcm_next;
    int32_t p1 = 0, p2 = 0;
    uint32_t a = start, n = 0, loop_n = 0;
    bool loops = false, found_loop = false;
    for (unsigned blocks = 0; blocks < 7282u; ++blocks) {  // at most 64 KB of BRR
        if ((a & 0xffffu) == loop) { loop_n = n; found_loop = true; }
        if (out + n + 16 > PCM_END) break;
        const uint8_t h = ram[a & 0xffffu];
        const unsigned shift = h >> 4, filter = (h >> 2) & 3u;
        for (unsigned i = 0; i < 16; ++i) {
            const uint8_t b = ram[(a + 1u + (i >> 1)) & 0xffffu];
            int32_t s = (int32_t)(int8_t)((i & 1u) ? (uint8_t)(b << 4) : b) >> 4;
            s = (s << shift) >> 1;
            if (shift >= 13u) s = (s >> 25) << 11;
            const int32_t q2 = p2 >> 1;  // p1, p2 are the doubled outputs (blargg's BRR)
            if (filter == 1) { s += p1 >> 1; s += (-p1) >> 5; }
            else if (filter == 2) { s += p1; s -= q2; s += q2 >> 4; s += (p1 * -3) >> 6; }
            else if (filter == 3) { s += p1; s -= q2; s += (p1 * -13) >> 7; s += (q2 * 3) >> 4; }
            s = (int16_t)(Clamp16(s) * 2);
            out[n++] = (int16_t)s;
            p2 = p1; p1 = s;
        }
        a += 9u;
        if (h & 1u) { loops = (h & 2u) != 0; break; }
    }
    PcmEntry *e = &PCM_INDEX[s_pcm_count++];
    e->start = start; e->loop = loop; e->pcm = out;
    e->words = n >> 1;
    e->loop_words = (loops && found_loop) ? loop_n >> 1 : 0xffffffffu;
    s_pcm_next = out + n + 8;  // 16 samples per block keeps 32-bit alignment
    return e;
}

// ---- voices --------------------------------------------------------------------------
static inline uint32_t Pitch(unsigned v)
{
    return (s_reg[v << 4 | 2] | (uint32_t)s_reg[v << 4 | 3] << 8) & 0x3fffu;
}

// FLG bits 0-4: the noise clock, one LFSR step every k_rate samples at 32 kHz. A DS noise
// channel steps once per timer overflow (16.756991 MHz / (65536 - timer)).
ARM7_COLD static uint16_t NoiseTimer(void)
{
    const uint32_t r = k_rate[s_reg[0x6c] & 31u];
    const uint32_t d = (r * 33514u) >> 6;  // r * 523.66 clock ticks
    return (uint16_t)(r == 0 || d >= 65536u ? 0 : 65536u - d);
}

// Echo level: one DS volume V (0..127) does both jobs, so pick the one whose echo train has the
// S-DSP's energy: sum V^2k = sum E^2 F^2k  =>  V^2 (1 - F^2 + E^2) = E^2 (all over 128).
ARM7_COLD static uint32_t EchoVol(uint8_t evol, uint8_t efb)
{
    const int32_t es = (int8_t)evol, fs = (int8_t)efb;
    const uint32_t e = (uint32_t)(es < 0 ? -es : es), f = (uint32_t)(fs < 0 ? -fs : fs);
    const uint32_t d = 16384u - f * f + e * e, want = e * e * 16384u;
    uint32_t v = 0;
    while (v < 127u && (v + 1u) * (v + 1u) * d <= want) ++v;
    return v;
}

ARM7_COLD static void EchoStop(void)
{
    REG_SNDCAP0CNT = 0; REG_SNDCAP1CNT = 0;
    SCHANNEL_CR(1) = 0; SCHANNEL_CR(3) = 0;
    s_echo_on = false;
}

ARM7_COLD static void EchoUpdate(void)
{
    s_echo_dirty = false;
    const uint32_t edl = s_reg[0x7d] & 15u, flg = s_reg[0x6c];
    if (s_reg[0x4d] == 0 || edl == 0 || (flg & 0x20u) || (s_reg[0x2c] | s_reg[0x3c]) == 0) {
        if (s_echo_on) EchoStop();
        return;
    }
    const uint32_t key = s_reg[0x2c] | (uint32_t)s_reg[0x3c] << 8 | (uint32_t)s_reg[0x0d] << 16 | (flg & 0x40u) << 24 | edl << 28;
    if (s_echo_on && key == s_echo_key) return;  // the driver rewrites these every tick
    s_echo_key = key;
    const bool mute = (flg & 0x40u) != 0;
    const uint32_t vl = mute ? 0 : EchoVol(s_reg[0x2c], s_reg[0x0d]);
    const uint32_t vr = mute ? 0 : EchoVol(s_reg[0x3c], s_reg[0x0d]);
    const uint32_t words = edl << 8;  // EDL * 512 16-bit samples
    if (s_echo_on && words == s_echo_words) {
        SCHANNEL_VOL(1) = (uint8_t)vl;
        SCHANNEL_VOL(3) = (uint8_t)vr;
        return;
    }
    EchoStop();
    for (uint32_t i = 0; i < words; ++i) { ECHO_BUF(0)[i] = 0; ECHO_BUF(1)[i] = 0; }
    s_echo_words = words;
    for (unsigned side = 0; side < 2; ++side) {
        const unsigned c = side ? 3u : 1u;
        SCHANNEL_SOURCE(c) = (uint32_t)ECHO_BUF(side);
        SCHANNEL_TIMER(c) = (uint16_t)(65536u - 524u);  // 32 kHz: also the capture's clock
        SCHANNEL_REPEAT_POINT(c) = 0;
        SCHANNEL_LENGTH(c) = words;
    }
    REG_SNDCAP0DAD = (uint32_t)ECHO_BUF(0); REG_SNDCAP0LEN = (uint16_t)words;
    REG_SNDCAP1DAD = (uint32_t)ECHO_BUF(1); REG_SNDCAP1LEN = (uint16_t)words;
    // Capture the left/right mixer (which includes channels 1/3: the feedback).
    REG_SNDCAP0CNT = SNDCAPCNT_START_BUSY | SNDCAPCNT_REPEAT | SNDCAPCNT_FORMAT_16BIT;
    REG_SNDCAP1CNT = SNDCAPCNT_START_BUSY | SNDCAPCNT_REPEAT | SNDCAPCNT_FORMAT_16BIT;
    SCHANNEL_CR(1) = SCHANNEL_ENABLE | SOUNDXCNT_REPEAT | SOUNDXCNT_FORMAT_16BIT | SOUNDXCNT_VOL_MUL(vl) | SOUNDXCNT_PAN(0);
    SCHANNEL_CR(3) = SCHANNEL_ENABLE | SOUNDXCNT_REPEAT | SOUNDXCNT_FORMAT_16BIT | SOUNDXCNT_VOL_MUL(vr) | SOUNDXCNT_PAN(127);
    s_echo_on = true;
}

ARM7_COLD static void KeyOn(unsigned v)
{
    const uint8_t *ram = Spc7_Ram();
    const uint32_t dir = (uint32_t)s_reg[0x5d] << 8, src = s_reg[v << 4 | 4];
    const uint32_t d = (dir + src * 4u) & 0xffffu;
    const uint16_t start = ram[d] | ram[(d + 1u) & 0xffffu] << 8;
    const uint16_t loop = ram[(d + 2u) & 0xffffu] | ram[(d + 3u) & 0xffffu] << 8;
    Voice7 *vo = &s_voice[v];
    SCHANNEL_CR(vo->ch) = 0;
    vo->env = 0;
    vo->counter = 0;
    vo->mode = (s_reg[v << 4 | 5] & 0x80u) ? 1 : 5;
    vo->vol = 0; vo->pan = 64; vo->vol_dirty = true;
    if (s_reg[0x3d] & (1u << v)) {  // NON: the noise generator replaces the sample
        const uint8_t ch = (uint8_t)(14u + s_noise_next);
        s_noise_next ^= 1u;
        for (unsigned u = 0; u < 8; ++u)  // take the channel from whoever had it
            if (s_voice[u].ch == ch) { s_voice[u].ch = k_voice_ch[u]; s_voice[u].mode = 0; }
        vo->ch = ch;
        vo->mode = (s_reg[v << 4 | 5] & 0x80u) ? 1 : 5;
        SCHANNEL_TIMER(ch) = NoiseTimer();
        SCHANNEL_CR(ch) = SCHANNEL_ENABLE | SOUNDXCNT_FORMAT_PSG | SOUNDXCNT_PAN(64);
        return;
    }
    vo->ch = k_voice_ch[v];
    const PcmEntry *e = Sample(start, loop);
    if (e->words == 0) { vo->mode = 0; return; }
    const unsigned c = vo->ch;
    SCHANNEL_SOURCE(c) = (uint32_t)e->pcm;
    SCHANNEL_TIMER(c) = PITCH_TABLE[Pitch(v)];
    uint32_t cr = SCHANNEL_ENABLE | SOUNDXCNT_FORMAT_16BIT | SOUNDXCNT_PAN(64);
    if (e->loop_words != 0xffffffffu && e->loop_words < e->words) {
        SCHANNEL_REPEAT_POINT(c) = (uint16_t)e->loop_words;
        SCHANNEL_LENGTH(c) = e->words - e->loop_words;
        cr |= SOUNDXCNT_REPEAT;
    } else {
        SCHANNEL_REPEAT_POINT(c) = 0;
        SCHANNEL_LENGTH(c) = e->words;
        cr |= SOUNDXCNT_ONE_SHOT;
    }
    SCHANNEL_CR(c) = cr;  // volume 0 until this tick's envelope step
}

ARM7_COLD static void Apply(uint32_t reg, uint32_t val)
{
    s_reg[reg] = (uint8_t)val;
    const uint32_t v = reg >> 4;
    switch (reg & 15u) {
    case 0: case 1: s_voice[v].vol_dirty = true; return;
    case 2: case 3:
        if (s_voice[v].mode && s_voice[v].ch < 14u) SCHANNEL_TIMER(s_voice[v].ch) = PITCH_TABLE[Pitch(v)];
        return;
    case 0xd: if (reg == 0x0d || reg == 0x4d || reg == 0x7d) s_echo_dirty = true; return;
    case 0xc:
        if (reg == 0x0c || reg == 0x1c) { for (unsigned i = 0; i < 8; ++i) s_voice[i].vol_dirty = true; return; }
        if (reg == 0x2c || reg == 0x3c) { s_echo_dirty = true; return; }
        if (reg == 0x4c) {  // KON
            for (unsigned i = 0; i < 8; ++i) if (val & (1u << i)) KeyOn(i);
            return;
        }
        if (reg == 0x5c) {  // KOFF
            for (unsigned i = 0; i < 8; ++i) if ((val & (1u << i)) && s_voice[i].mode) s_voice[i].mode = 4;
            return;
        }
        if (reg == 0x6c) {  // FLG: soft reset keys everything off; mute; echo; noise clock
            if (val & 0x80u) for (unsigned i = 0; i < 8; ++i) { s_voice[i].mode = 0; SCHANNEL_CR(s_voice[i].ch) = 0; }
            for (unsigned i = 0; i < 8; ++i) {
                s_voice[i].vol_dirty = true;
                if (s_voice[i].mode && s_voice[i].ch >= 14u) SCHANNEL_TIMER(s_voice[i].ch) = NoiseTimer();
            }
            s_echo_dirty = true;
        }
        return;
    default: return;
    }
}

// One envelope step (the S-DSP's rules for ADSR and GAIN).
static void EnvStep(unsigned v, Voice7 *vo)
{
    const uint8_t adsr1 = s_reg[v << 4 | 5], adsr2 = s_reg[v << 4 | 6], gain = s_reg[v << 4 | 7];
    int32_t env = vo->env;
    switch (vo->mode) {
    case 1: env += (adsr1 & 15u) == 15u ? 1024 : 32;
        if (env > 0x7ff) { env = 0x7ff; vo->mode = 2; }
        break;
    case 2: env -= ((env - 1) >> 8) + 1;
        if ((uint32_t)(env >> 8) <= (uint32_t)(adsr2 >> 5)) vo->mode = 3;
        break;
    case 3: env -= ((env - 1) >> 8) + 1; break;
    case 5:
        switch ((gain >> 5) & 3u) {
        case 0: env -= 32; break;
        case 1: env -= ((env - 1) >> 8) + 1; break;
        case 2: env += 32; break;
        default: env += env < 0x600 ? 32 : 8; break;
        }
        break;
    default: break;
    }
    vo->env = env < 0 ? 0 : env > 0x7ff ? 0x7ff : env;
}

static uint32_t Rate(unsigned v, const Voice7 *vo)
{
    const uint8_t adsr1 = s_reg[v << 4 | 5], adsr2 = s_reg[v << 4 | 6], gain = s_reg[v << 4 | 7];
    switch (vo->mode) {
    case 1: return k_rate[(adsr1 & 15u) * 2u + 1u];
    case 2: return k_rate[((adsr1 >> 4) & 7u) * 2u + 16u];
    case 3: return k_rate[adsr2 & 31u];
    case 5: return (gain & 0x80u) ? k_rate[gain & 31u] : 0;
    default: return 0;
    }
}

static void Envelope(unsigned v, Voice7 *vo)
{
    const int32_t before = vo->env;
    if (vo->mode == 4) {  // release: -8 per sample
        vo->env -= 8 * 32;
        if (vo->env <= 0) { vo->env = 0; vo->mode = 0; SCHANNEL_CR(vo->ch) = 0; }
    } else if (vo->mode == 5 && !(s_reg[v << 4 | 7] & 0x80u)) {  // direct gain
        vo->env = (s_reg[v << 4 | 7] & 0x7fu) << 4;
    } else {
        const uint32_t rate = Rate(v, vo);
        if (rate) {
            vo->counter += 32;
            while (vo->counter >= (int32_t)rate) { vo->counter -= (int32_t)rate; EnvStep(v, vo); }
        }
    }
    if (vo->env != before) vo->vol_dirty = true;
}

static inline uint32_t Abs8(uint8_t x) { const int32_t s = (int8_t)x; return (uint32_t)(s < 0 ? -s : s); }

static void Volume(unsigned v, Voice7 *vo)
{
    vo->vol_dirty = false;
    // 7-bit levels: |VOL| (0..128) * env (0..2047) >> 11, then * |MVOL| >> 7.
    uint32_t l = (Abs8(s_reg[v << 4]) * (uint32_t)vo->env) >> 11;
    uint32_t r = (Abs8(s_reg[v << 4 | 1]) * (uint32_t)vo->env) >> 11;
    l = (l * Abs8(s_reg[0x0c])) >> 7;
    r = (r * Abs8(s_reg[0x1c])) >> 7;
    if (s_reg[0x6c] & 0x40u) l = r = 0;  // FLG mute
    // DS: left = vol * (128 - pan), right = vol * pan (over 128), so vol = (l + r) / 2.
    const uint32_t sum = l + r;
    uint32_t vol = sum >> 1, pan = 64;
    if (sum) {  // pan = 128 r / (l + r), by shift-and-subtract (the ARM7 has no divider)
        uint32_t num = r << 7, q = 0;
        for (int b = 7; b >= 0; --b) if ((sum << b) <= num) { num -= sum << b; q |= 1u << b; }
        pan = q > 127u ? 127u : q;
    }
    if (vol > 127u) vol = 127u;
    if (vol != vo->vol) { SCHANNEL_VOL(vo->ch) = (uint8_t)vol; vo->vol = (uint8_t)vol; }
    if (pan != vo->pan) { SCHANNEL_PAN(vo->ch) = (uint8_t)pan; vo->pan = (uint8_t)pan; }
}

// 1 kHz timer IRQ: advance the play clock 32 samples, apply due writes, step envelopes.
static void Tick(void);
void Dsp7_Tick(void)
{
    const uint32_t t0 = Clock7();
    Tick();
    ((ArdsShared *)ARDS_SHARED_ARM7)->dsp_ticks += Clock7() - t0;
}

static void Tick(void)
{
    const uint32_t produced = Spc7_Now();
    if (s_flush_pcm) FlushPcm();
    if (!s_playing) {
        if (produced < LATENCY) return;
        s_play = produced - LATENCY;
        s_playing = true;
    }
    s_play += TICK;
    const int32_t ahead = (int32_t)(s_play - (produced - LATENCY / 4u));
    if (ahead > 0) s_play -= (uint32_t)ahead;  // the game runs slow: wait for it
    if ((int32_t)(produced - s_play) > (int32_t)(4u * LATENCY)) s_play = produced - LATENCY;  // catch up
    uint32_t h = s_ev_head;
    const uint32_t t = s_ev_tail;
    while (h != t) {
        volatile uint32_t *e = EVENTS + ((h & (EVENT_MAX - 1u)) << 1);
        if ((int32_t)(e[0] - s_play) > 0) break;
        const uint32_t rv = e[1];
        ++h;
        Apply(rv >> 8 & 0x7fu, rv & 0xffu);
    }
    s_ev_head = h;
    if (s_echo_dirty) EchoUpdate();
    for (unsigned v = 0; v < 8; ++v) {
        Voice7 *vo = &s_voice[v];
        if (!vo->mode) continue;
        Envelope(v, vo);
        if (vo->vol_dirty) Volume(v, vo);
    }
}
