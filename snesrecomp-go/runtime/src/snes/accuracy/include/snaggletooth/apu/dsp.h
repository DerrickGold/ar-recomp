#pragma once

// Adapted from Snaggletooth include/snaggletooth/apu/dsp.h at commit
// 321cb3eddde1fe0474eab31e5a88d32f413a7ff6.
// Copyright (c) 2026 Eric Tomasso. SPDX-License-Identifier: MIT.
// See runtime/licenses/Snaggletooth-LICENSE.txt.

// The S-DSP — the sound chip the SPC700 drives through the DSPADDR/DSPDATA
// registers. This header carries the DSP's state as a value and the voice
// sample pipeline's pure mechanisms: BRR sample decode (turning a 9-byte
// compressed block into sixteen 15-bit samples), the sample-directory read,
// the per-voice BRR streaming interlock under a pitch counter, 4-point
// Gaussian interpolation over the stream's four most recent samples, the shared
// noise generator, the volume envelope, and the output stage — envelope
// application, per-voice volume, the eight-voice sum, master volume, and the
// mute gate, into a 32 kHz stereo frame.
//
// A BRR block is decoded exactly as the hardware does — the four integer
// filters, the shift-13..15 anomaly, and the clamp-to-16-then-clip-to-15
// sequence whose dirt-effect and lost-sign glitches are behaviors to
// reproduce, not to sanitize. The same exactness holds for interpolation: the
// Gaussian table is the hardware's ROM data, and the kernel keeps the
// hardware's partial overflow handling, documented wrap included.
//
// The output stage runs the hardware's mixer chain. Each voice's sample — its
// interpolated BRR output, or the shared noise level when the voice's NON bit
// is set — is scaled by the voice's 11-bit envelope into the internal
// -4000h..+3FFFh amplitude, then by its signed per-voice left/right volume, and
// the eight results are summed with a 16-bit clamp after every addition. The
// summed mix is then scaled by the signed master volume (MVOLL/MVOLR), the echo
// unit's output is added through the echo volume (EVOLL/EVOLR), and, when FLG
// bit 6 is set, the frame is muted to silence — mute stops the emitted frame
// only; every voice, the noise generator, the envelopes and the echo unit keep
// advancing.
//
// Every volume multiply — MVOL, EVOL, EFB, and each FIR coefficient — yields a
// 16-bit result and wraps. A coefficient of -128 is the one value whose product
// can leave that range, which is why the additions, not the products, are where
// the chain saturates.
//
// The echo unit is a delay line in APU RAM: each sample it reads the oldest 4-byte
// entry of a ring buffer based at ESA*100h, runs a per-channel 8-tap FIR filter
// over the last eight entries, adds that output to the main mix through EVOL, and
// — unless FLG bit 5 disables echo writes — mixes the EON-enabled voices with the
// FIR output scaled by the echo feedback (EFB) and writes the result back over the
// entry it read. The buffer size is EDL<<9 entries (EDL zero gives a single-entry
// buffer); with writes disabled the buffer is a static loop that keeps feeding the
// filter. Echo samples are 15 bits stored left-justified in a 16-bit word, so a
// read arithmetic-shifts right one and a write clears bit 0.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace snaggletooth {

// The four most recently decoded samples of a voice's BRR stream — the window
// the Gaussian kernel interpolates over. The hardware references name the
// taps new/old/older/oldest; `new` is a C++ keyword, so the newest tap is
// `newest` here.
struct SampleWindow {
  std::int16_t newest = 0;
  std::int16_t old = 0;
  std::int16_t older = 0;
  std::int16_t oldest = 0;
};

// The volume envelope's phase. Even in a GAIN mode the hardware tracks an
// Attack/Decay/Sustain phase, but that phantom tracking has no audible effect
// until a mid-note switch to ADSR mode, so only the ADSR path drives phase
// transitions here. A voice powers on in Release (envelope 0), matching the
// post-reset state where FLG holds every voice keyed off.
enum class EnvPhase : std::uint8_t { Attack, Decay, Sustain, Release };

// A voice's streaming position through its BRR data. The pitch counter's bits
// 15-12 are the sample position within the current block, bits 11-4 the
// Gaussian interpolation index, and the low bits accumulate the fractional
// step. The decode cursor runs three samples ahead of the counter's position,
// so the window's `newest` at position p is stream sample p+3 — the alignment
// the hardware's decode buffering produces. `brrSampleIndex` is the next
// sample the cursor decodes within its block; 16 means the block is exhausted
// and the next decode performs the block transition (chaining to the next
// block, or jumping to the loop address after an end block) before decoding.
//
// The envelope fields carry the 11-bit level (0..0x7FF), its phase, the 5-sample
// post-key-on startup countdown (during which the voice outputs silence and the
// envelope holds still — the stream advances from the countdown's second call
// on, the first decoding nothing while the start pointer and the prime wait
// for the next sample's directory and load slots, crossing whole sample
// positions while the fractional remainder is discarded, so the first sounding
// sample interpolates from index 0), and the Bent-Increase
// reference — the value the selected mode computed last sample, which the GAIN
// Bent-Increase mode reads to choose its +32/+8 step. Every mode computes that
// value every sample, so a rate of 0 supplies one while holding the level still,
// and it is kept unclipped: a value driven below zero or carried past 0x7FF both
// read at or past 0x600 and force the +8 branch.
//
// computesSinceKeyOn counts the voice's per-sample compute calls since its last
// key-on load, saturating high. The keying poll reads it to grade a key-on
// landing inside the voice's silent key-on span — the five startup calls plus
// the first live compute, whose output is still silent because a sample is
// scaled by the envelope standing before its update: absorbed outright at the
// poll right after the keying, and from the next poll on the countdown re-arms
// while the stream stands.
struct VoiceState {
  std::uint16_t brrAddress = 0;
  // The block the DECODER is in. The decoder fills the voice's sample buffer a
  // group of four samples ahead of the interpolation cursor, so it enters each
  // block while the cursor is still eight samples back in the block before —
  // and it is the decoder that resolves where a block chains (the next block,
  // or the loop address for an end block) and that sets ENDX as it leaves a
  // block whose header carries the end flag. brrAddress follows this value
  // when the cursor exhausts its block; the two agree except over the tail of
  // each block, where the decoder has moved on.
  std::uint16_t decoderAddress = 0;
  // The block whose header the per-sample end/loop check reads. It follows
  // decoderAddress, but only as of the voice's live samples — and one sample
  // behind them: a key-on's silent span leaves it standing — whether the
  // startup walks the cursor or holds it (startupWalks below) — and the first
  // live compute's movement reaches it only at the second live sample's
  // check. So while the countdown runs, and at the first two live samples'
  // checks, the check still reads the block standing when the voice last ran
  // live (the start block, for a fresh key-on). That gap is what lets a
  // startup whose decoder crossed into an End+Mute block publish its first
  // attack steps before the check lands.
  std::uint16_t headerAddress = 0;
  std::uint8_t brrSampleIndex = 0;
  std::uint16_t pitchCounter = 0;
  SampleWindow window{};
  // The decoded-sample ring between the decoder and the window. BRR data is
  // decoded four samples at a time, ahead of the cursor: a key-on primes the
  // first three groups — twelve samples, every byte read at the prime — and
  // the consumption of a group's third sample schedules the decode of the
  // group two on (the schedule below carries it), so a group's bytes are read
  // from RAM several samples before its first sample sounds, and a RAM write
  // after that read does not reach the samples already decoded (`Misc/brr not
  // always decoding` rewrites a parked voice's block and the voice still plays
  // its twelve primed samples; `Order/pitch after brr` rewrites the header
  // sample by sample under a moving voice and reads which shift each group
  // took). The ring holds the decoded, not-yet-consumed samples; a state
  // seeded without priming (count 0) decodes at consumption instead — the
  // hardware never runs unprimed, but directly-seeded mid-stream states have
  // no ring to pop.
  std::array<std::int16_t, 12> pending{};
  std::uint8_t pendingHead = 0;
  std::uint8_t pendingCount = 0;
  // The group decodes the cursor's advances have scheduled, each naming the
  // block the group lies in and its first in-block sample index. A group's
  // three bytes are read from RAM in three slots: the header at the
  // scheduling itself (the compute that consumed the third sample of the
  // group two back), held here; the first data byte at the voice's BRR load
  // slot in the next sample (five slots before voice 0's compute, the compute
  // slot itself for the other voices), also held here; and the second data
  // byte at the voice's S4 slot of that sample, one after the compute. The
  // first two samples decode at that compute and the last two at the S4 —
  // unless the advance would otherwise consume past the ring, when the S4
  // half decodes at the compute too. A CPU write that lands between a byte's
  // read and the next reaches the later byte and not the earlier one
  // (`Timing/Voice/V3 BRR.header.03`, `BRR.sample.lsb`, `BRR.sample.msb` and
  // `Order/pitch after brr` measure the three slots).
  // A modulated step can carry the cursor across two boundaries in one
  // sample (the position clamps at 7FFFh, seven samples on), so the schedule
  // holds two; a pair scheduled together decodes in full at the compute.
  // bytesLoaded is clear for a decode the slot schedule has not loaded — a
  // state's first, frame-at-once sample and the single-voice call — which
  // read the data bytes at the decode.
  struct GroupDecode {
    std::uint16_t address = 0;
    std::uint8_t offset = 0;
    std::uint8_t header = 0;
    std::uint8_t firstByte = 0;
    bool bytesLoaded = false;
    // Samples of the group already decoded: the compute decodes the first two
    // (the loaded first byte's) and the voice's S4 slot the last two, reading
    // the second data byte from RAM there — each half ahead of any sample the
    // cursor can reach (see decodeGroupAhead).
    std::uint8_t decodedSamples = 0;
    // Set when the header was read at the group's scheduling itself (the
    // trigger-2 form): the load slot then supplies only the first data byte.
    bool headerCaptured = false;
  };
  std::array<GroupDecode, 3> scheduledDecodes{};
  std::uint8_t scheduledDecodeCount = 0;
  // The header the voice's BRR load slot read for this sample's end/loop
  // check; headerLoaded is clear while no load slot has run (a state's first,
  // frame-at-once sample and the single-voice call read RAM at the check).
  std::uint8_t loadedHeader = 0;
  bool headerLoaded = false;
  // The loop address the voice's directory slot read this sample — the entry
  // `DIR`/`VxSRCN` select, read at T22 for voice 0 and one slot before the
  // compute for voices 1-7 — which the decoder's loop jump at the compute then
  // takes. A write to the directory landing after that slot reaches the next
  // sample's read, not this jump (`Timing/Voice/V2 dir.loop.lsb`/`.msb`).
  // loopPointerLoaded is clear while no directory slot has run (a state's
  // first, frame-at-once sample and the single-voice call read the directory
  // at the jump).
  std::uint16_t loopPointer = 0;
  bool loopPointerLoaded = false;
  // The `VxSRCN` value the voice's source slot read this sample — T18 for
  // voice 0, T21 for voice 1, T(3v-6) for voices 2-7, four slots before the
  // directory slot (twelve for voice 1, whose source slot is in the previous
  // sample) — which both directory reads select the entry with. A `VxSRCN`
  // write landing after that slot reaches the next sample's read
  // (`Timing/Voice/V1 srcn.start`/`.loop`). srcnLoaded is clear while no
  // source slot has run (a state's first, frame-at-once sample, the
  // single-voice call and the un-slotted restart read the register live).
  std::uint8_t srcn = 0;
  bool srcnLoaded = false;
  // The `VxPITCHL` byte the voice's directory slot read this sample — T22 for
  // voice 0, T(3v-2) for voices 1-7 — joined at the next slot by `VxPITCHH`
  // into pitchPending (`Timing/Voice/V2 pitchl`, `V3 pitchh`).
  std::uint8_t pitchLow = 0;
  // The pair the voice's pitch slots read this sample, or a key-on's scheduled
  // capture: it becomes DspState::pitchLatch — the step the compute's advance
  // takes — once this sample's compute has run, so it reaches the NEXT
  // sample's advance (see DspState::pitchLatch).
  std::uint16_t pitchPending = 0;
  bool pitchPendingValid = false;
  // The `VxADSR1` the voice's directory slot read this sample, which the
  // compute's envelope step runs under: a write landing after that slot
  // reaches the next sample's step (`Timing/Voice/V2 adsr0.0F`/`.70`/`.80`).
  // adsr1Loaded is clear while no directory slot has run (a state's first,
  // frame-at-once sample and the single-voice call read the register live).
  std::uint8_t adsr1 = 0;
  bool adsr1Loaded = false;
  // The decoder's filter history — the two most recently DECODED samples,
  // which run ahead of the window's consumed taps.
  std::int16_t decodePrev1 = 0;
  std::int16_t decodePrev2 = 0;
  std::uint16_t envelope = 0;
  EnvPhase phase = EnvPhase::Release;
  std::uint8_t konDelay = 0;
  std::uint8_t computesSinceKeyOn = 0xFF;
  // Computes left before the voice's pitch slots read the register pair again
  // — armed to the six of the silent span by every consumed key-on and counted
  // down at each compute, so the seventh compute's reads are the first live
  // ones for every voice (see DspState::pitchLatch).
  std::uint8_t pitchCaptureHold = 0;
  // A full restart the keying poll consumed, waiting for the voice's own
  // compute. The poll arms the countdown and the counter at once, but the
  // stream, envelope and phase stand until that compute has prepared one more
  // sample from them — the final pre-key-on sample, which still sounds — and
  // then applies the restart (see pollKeying).
  bool restartPending = false;
  // A restart the voice's compute applied, whose stream has not been read
  // yet: the start pointer is read at the voice's directory slot of the next
  // sample — T22 for voice 0, T(3v-2) for voices 1-7 (`Timing/Voice/V2
  // dir.start.lsb`/`.msb`) — and the start block's first three groups at that
  // sample's BRR load slot, ahead of its compute. Clear on a state without a
  // slot schedule, which reads both at the restart.
  bool startPending = false;
  // Whether this key-on's silent span advances the stream. A key-on that
  // interrupts a voice whose level stands above zero while its old OUTPUT is
  // silent walks its fresh stream through the silent span and the first live
  // compute at the captured pitch (`KON/kon decoding when another kon`: the
  // interrupted startup's output has not sounded yet). A re-key of a voice
  // whose old output was sounding holds the stream at the primed start until
  // the first live compute has read it, so that sample interpolates the
  // stream's first four samples at fraction 0 — whatever the voice's age
  // (`Random/brr before playing`: seven re-keys of a $7F0 voice after about a
  // second, every one held; `Timing/Voice/V3 BRR.sample.*`: young, loud
  // re-keys, every row's reads on the held cadence) — and so does a key-on at
  // level zero (`Misc/brr addr wrap-around`).
  bool startupWalks = false;
  std::uint16_t bentGainRef = 0;
};

// One 32 kHz stereo output sample: the eight-voice mix through the master volume,
// the echo unit, and the mute gate.
struct StereoFrame {
  std::int16_t left = 0;
  std::int16_t right = 0;

  [[nodiscard]] bool operator==(const StereoFrame&) const noexcept = default;
};

// The stamp a DSP-written register carries before the CPU has ever written it
// (see DspState::cycleCount).
inline constexpr std::uint64_t kNoCpuWrite = ~std::uint64_t{0};
[[nodiscard]] constexpr std::array<std::uint64_t, 8> noCpuWrites() noexcept {
  std::array<std::uint64_t, 8> stamps{};
  stamps.fill(kNoCpuWrite);
  return stamps;
}

// The S-DSP's state as a value: snapshot by copy, restore by assignment. The
// 128-byte register file the CPU reaches through DSPADDR/DSPDATA lives here
// (ApuState carries only the DSPADDR latch beside it). Indexing or
// iterating a DspState reaches its register file, so the machine's overlay
// reads and writes a DSP register as dsp[reg]; the envelope counter, the noise
// generator, the echo unit and the voices' streaming state are named members
// beside it. The sample clock is not one of them — the machine owns the single
// counter that drives both the timers and the sample boundaries.
struct DspState {
  std::array<std::uint8_t, 128> regs{};

  // The global counter that gates every envelope/noise rate. It powers on at 0,
  // decrements once per 32 kHz sample, and wraps to 0x77FF when it would pass
  // below 0 (the first sample after reset wraps). A rate fires this sample when
  // (globalCounter + offset[rate]) % period[rate] == 0. The advance runs at
  // slot T31 ahead of the checks that read it there — voice 0's envelope and
  // the noise step read the just-advanced value, the same value voices 1-7
  // read at their compute slots in the following frame.
  std::uint16_t globalCounter = 0;

  // DSP samples elapsed since power-on. Only its parity is load-bearing: the
  // KON/KOFF poll runs on even-indexed samples (a fixed choice that settles the
  // hardware's power-on poll-phase race).
  std::uint32_t sampleIndex = 0;

  // The internal key-on value (one bit per voice). A write to the KON register
  // arms it with the value written; the KON/KOFF poll keys the armed voices on
  // and clears it. So a key-on takes effect on the write and happens once,
  // while the register keeps its value to be read back — unlike KOFF, which
  // the poll reads from its register and which acts for as long as a bit stays
  // set. Two writes between polls arm only the second.
  std::uint8_t internalKon = 0;

  // The bits the last poll keyed on. They are struck from internalKon at T30 of
  // the next polling sample — one slot before that poll reads — and the strike
  // takes a CPU write issued in the two cycles before it with them, so a KON
  // write at T28 or T29 of a polling sample keys nothing on while one at T30
  // reaches the poll a slot later. A write older than those two cycles stands,
  // whichever sample it landed in. spc_dsp6 `Timing/Misc/29 kon cleared` keys
  // all eight voices and writes KON again one cycle later per row, reading how
  // long each row takes to reach the echo tape; `KON/kon decoding when another
  // kon` writes a whole sample ahead of the strike and is untouched by it.
  std::uint8_t consumedKon = 0;

  // The four registers that describe every voice at once, each read once a
  // sample at its own slot rather than by the voice work that consumes it:
  // PMON at T28, and NON, EON and DIR together at T29. So one CPU write reaches
  // all eight voices on the same sample, and the voices whose compute precedes
  // the read — every voice but 0 — carry the previous sample's value into it.
  // spc_dsp6 `Timing/Misc/27 pmon`, `28 non` and `28 eon` pulse the register
  // for five cycles at one slot per row: the ROM's rows are the same for all
  // eight voices, and a per-voice read fits them at no slot and no pulse width.
  // `28 dir` is the same act one register on — fullsnes reads NON, EON and DIR
  // in one line of its register array and Anomie loads the three in one step.
  std::uint8_t latchedPmon = 0;
  std::uint8_t latchedNon = 0;
  std::uint8_t latchedEon = 0;
  std::uint8_t latchedDir = 0;

  // The extra stage of the VxENVX read-back pipeline: each voice's S9 slot writes
  // the value computed one sample earlier and stages the fresh one, so a CPU read
  // of VxENVX lags the envelope compute by one sample more than the in-slot
  // prepared/held split alone gives. Measured against spc_dsp6's `KON/envx
  // during kon`, whose sync vernier is anchored to voice 0's ENVX publish.
  std::array<std::uint8_t, 8> envxStage{};

  // ENDX bits computed but not yet readable, one per voice. A voice's compute
  // stages its end-flag set here and the bit reaches the register at the
  // voice's S7 slot, three slots on — for voice 0 that is the following
  // sample's T3, so a CPU read at the sample boundary still sees the old value
  // (spc_dsp6 `Order/endx after final brr decode` reads every voice's bit
  // clear on one sample and set on the next, voice 0 included). A key-on's
  // clear, landing at the same slot, drops a staged set; the register's
  // acknowledge write does not — the set still lands, unless the acknowledge
  // was issued in the two cycles before the slot (endxWriteCycle), in which
  // case the DSP's write is the one lost.
  std::uint8_t preparedEndx = 0;

  // ENDX clears a key-on has scheduled, one bit per voice: a slot-scheduled
  // restart clears the voice's bit at its S7 slot — four slots after the
  // compute that applied it — not at the compute itself. spc_dsp6
  // `Timing/Voice/V7 endx cleared` reads the bit per cycle after a key-on and
  // sees it standing through the compute slot, clear from S7 on, for every
  // voice. A clear pending at S7 wins over a set staged for the same slot.
  std::uint8_t pendingEndxClear = 0;

  // DSP clock cycles run — one per stepDspCycle call, counted before the slot
  // runs — and, per DSP-written register, the count at the CPU's last write to
  // it (kNoCpuWrite until one lands; cpuWriteDspRegister stamps them). The
  // DSP writes VxOUTX at S8, VxENVX at S9 and ENDX at S7, but a CPU write to
  // the register issued in the two cycles before that slot survives it: the
  // DSP's write is lost and the register keeps the CPU's byte. spc_dsp6
  // `Timing/Voice/V8 outx`, `V9 envx` and `V7 endx set` each write the
  // register at one slot per row and read it five cycles later; the DSP's
  // value shows for exactly three consecutive rows, ending two slots short
  // of its write slot (Anomie: "a write up to 2 cycles earlier will overwrite
  // the new value"). A write three or more cycles ahead is overwritten as
  // before. Plain values — a snapshot carries a write still standing.
  std::uint64_t cycleCount = 0;
  std::array<std::uint64_t, 8> outxWriteCycle = noCpuWrites();
  std::array<std::uint64_t, 8> envxWriteCycle = noCpuWrites();
  std::uint64_t endxWriteCycle = kNoCpuWrite;
  // The same two-cycle window governs the internal key-on twice over: the T30
  // strike takes a KON write issued inside it (see consumedKon), and a key-on
  // the poll takes from a write issued inside it is never absorbed into a
  // standing startup.
  std::uint64_t konWriteCycle = kNoCpuWrite;

  // The one shared noise generator's 15-bit level, in the internal sample range
  // -4000h..+3FFFh, seeded to -4000h at power-on and reset. A voice whose NON bit
  // is set outputs this level in place of its interpolated BRR sample; the level
  // advances by the documented 15-bit LFSR at the FLG noise rate, shared by every
  // NON voice. It is machine state — snapshot and restore carry it.
  std::int16_t noiseLevel = -0x4000;

  // The echo unit's state. echoIndex is the ring position (in 4-byte entries) that
  // walks the echo buffer in APU RAM; echoLength is the applied entry count
  // (EDL<<9), taken only when echoIndex is 0, so an EDL change takes up to a full
  // buffer to take effect. echoAppliedEsa is the base the unit's reads and writes
  // address (ESA*100h): the raw ESA and EDL registers are loaded at slot T30 and
  // applied at T31, so a CPU write to either reaches the buffer one sample later
  // than the write itself — spc_dsp6 `Misc/$F0-$FF are not ram` calibrates its
  // echo write bursts to that lag, flipping ESA mid-ring and counting on the
  // in-flight sample still landing at the old base. The per-channel FIR history
  // holds the last eight entries read from the buffer, newest at echoFirPos; the
  // two channels filter separately with the same coefficients. echoFirCoeff holds
  // the eight coefficients as the sample captured them — FIR0 at T23, FIR1 and
  // FIR2 at T24, FIR3 to FIR5 at T25, FIR6 and FIR7 at T26 — so a CPU write to
  // one of them reaches this sample's filter only if it lands before that
  // coefficient's own slot. All plain value
  // fields — the snapshot carries them; power-on and reset default them to zero,
  // and a seeded state's first (frame-at-once) sample reads the live registers
  // and warms the applied values at its close.
  std::uint16_t echoIndex = 0;
  std::uint16_t echoLength = 0;
  std::uint8_t echoAppliedEsa = 0;
  std::array<std::int16_t, 8> echoFirLeft{};
  std::array<std::int16_t, 8> echoFirRight{};
  std::array<std::int8_t, 8> echoFirCoeff{};
  std::uint8_t echoFirPos = 0;

  // The eight voices' streaming state, beside the register file.
  std::array<VoiceState, 8> voices{};

  // --- The intra-sample slot pipeline ---
  //
  // The DSP runs one of a sample's 32 clock slots per machine cycle. These value
  // fields (snapshot-legal, defaulted to the seed shape) carry the frame being
  // assembled across its slots and the voice-0 output pipeline across the frame
  // wrap. A standalone DspState is self-driving: it advances slotCursor itself, so
  // the machine never passes it redundant phase.
  //
  // slotCursor is the next slot Tk (0..31) a stepDspCycle call runs. primed marks
  // whether the pipeline scratch is live: a freshly seeded state has no prepared
  // voice-0 output, so its first frame computes at once — byte-identical to the
  // frame-at-once model — and primes the pipeline at its close; every later frame
  // is fully slot-scheduled and voice 0's output rides one update behind voices
  // 1-7 (the hardware's envelope pipeline).
  std::uint8_t slotCursor = 0;
  bool primed = false;

  // The frame under construction: the running left/right voice mix and the
  // EON-enabled echo send, each clamped to signed 16 bits after every voice's
  // volume step, and the finished stereo frame the wrap delivers (finalized by
  // the left slot T27 and the right slot T28).
  std::int32_t mixLeft = 0;
  std::int32_t mixRight = 0;
  std::int32_t echoSendLeft = 0;
  std::int32_t echoSendRight = 0;
  StereoFrame slotFrame{};

  // The echo write in flight. echoWriteEntry is the ring entry this sample owns,
  // fixed when the left word is read at T23 and addressed by the right read, by
  // the feedback, and by the write itself. The feedback value is computed at T27,
  // where EFB is read, but the buffer bytes land at the write slots — the left
  // word at T30, the right word at T31 — so a CPU read of the entry between those
  // slots still sees the old sample. Plain values: the snapshot carries a write
  // caught between its compute and its slots.
  bool echoWritePending = false;
  std::uint16_t echoWriteEntry = 0;
  std::array<std::uint8_t, 4> echoWriteBytes{};

  // Each voice's amplitude, computed at the voice's S3 slot and applied at its
  // S4/S5 volume slots. Voice 0's is prepared at slot T31 for the following frame
  // — the one-update pipeline lag — while voices 1-7 compute and apply within one
  // frame.
  std::array<int, 8> voiceAmplitude{};

  // Project addition (not Snaggletooth, not emulated state): an optional host
  // tap that lets the embedder substitute the sample a voice contributes to
  // the mix and the echo send. The BRR stream, envelope, ENDX/ENVX/OUTX,
  // pitch modulation and voiceAmplitude all stay native, so nothing the SPC
  // program can observe changes. Never serialised and never hashed; a null
  // callback means stock behaviour.
  struct VoiceTap {
    void* context = nullptr;
    // The voice's start pointer was just read from the sample directory.
    void (*started)(void* context, std::size_t voice, std::uint8_t srcn,
                    std::uint16_t start) = nullptr;
    // The stream advanced by `delta` (4.12 fixed point; 0x1000 = one sample).
    void (*advanced)(void* context, std::size_t voice,
                     std::uint32_t delta) = nullptr;
    // Return true and write *sample to substitute this voice's mix sample.
    bool (*sample)(void* context, std::size_t voice,
                   std::int16_t* sample) = nullptr;
  };
  VoiceTap tap{};

  // The amplitude each voice folds into the mix and the echo send. Equal to
  // voiceAmplitude unless the tap substituted the sample. Not serialised: the
  // embedder copies voiceAmplitude here after loading a state.
  std::array<int, 8> voiceMixAmplitude{};

  // Each voice's amplitude from the sample BEFORE the one in voiceAmplitude —
  // the value the next voice's pitch modulation reads. A voice's compute moves
  // its standing amplitude here before overwriting it, so voice n's S3 scales its
  // step by voice n-1's output one sample back, never by the amplitude voice n-1
  // computed three slots earlier in the same sample.
  std::array<int, 8> modulatorAmplitude{};

  // VxOUTX and VxENVX are computed at a voice's S3 slot but do not become readable
  // in the register file until its later output slots (S8/S9). These hold the
  // computed-but-not-yet-visible bytes; a CPU read before the visibility slot sees
  // the previous sample's value, and a CPU write issued up to two cycles
  // before that slot outlives the slot's own write (cycleCount below). Voice
  // 0's visibility slots fall in the following frame, so its OUTX/ENVX ride
  // one frame behind, matching its output.
  std::array<std::uint8_t, 8> preparedOutx{};
  std::array<std::uint8_t, 8> preparedEnvx{};

  // The step each voice's next compute advances by. A voice's stream advance
  // does not read VxPITCHL/H at the compute: a live voice reads them at its
  // own slots each sample — VxPITCHL at the directory slot (T22 for voice 0,
  // T(3v-2) for voices 1-7) and VxPITCHH one slot later (T23; the compute
  // slot itself for voices 1-7, read before the compute runs in it) — and
  // the pair read in one sample is the step of the NEXT sample's advance: the
  // hardware advances the position after the sample's output is formed, one
  // step after the read, and this model advances before it interpolates. So a
  // write landing after a voice's pitch slots reaches the advance two
  // computes on (`Timing/Voice/V2 pitchl`, `V3 pitchh`: a five-cycle pulse is
  // caught by each voice at exactly those slots). Every consumed key-on
  // suspends the voice's slot reads for seven samples
  // (VoiceState::pitchCaptureHold) and schedules one capture of its own at
  // the next poll-parity sample's first slot (pitchReloadPending) — landing
  // in voice 0's compute that sample and in voices 1-7's the sample after —
  // so a bare pitch write during the hold never reaches the stream, while one
  // riding a key-on lands through that scheduled capture, quantized to the
  // keying poll's every-other-sample grid. A freshly seeded state captures
  // the register values before its first sample, keeping that frame
  // byte-identical to the frame-at-once model. Measured against spc_dsp6:
  // `KON/kon then change pitch`'s bare one-sample pitch pulse leaves nothing
  // during the hold and exactly one sample's advance after it — every
  // alignment — while `KON/kon decoding when another kon`'s mid-startup
  // freezes, each riding a KON write, land poll-quantized in pairs.
  std::array<std::uint16_t, 8> pitchLatch{};

  // One bit per voice: a consumed key-on scheduled the voice's pitch capture
  // for the next poll-parity sample's start (see pollKeying).
  std::uint8_t pitchReloadPending = 0;

  // The echo unit's FIR output for the frame, filtered at T26 once the last two
  // coefficients are captured and added to the master-scaled mix through the echo
  // volume at the left/right output slots (T27/T28); the feedback is computed at
  // T27, the write-back lands at T30/T31 and the ring advance at T31.
  int echoFirOutLeft = 0;
  int echoFirOutRight = 0;

  // The echo unit's one-slot staging: the FLG bit-5 write gate is loaded one slot
  // ahead of each buffer word it governs (T29 for T30's left word, T30 for T31's
  // right word), and the raw ESA/EDL registers are loaded at T30 for T31's
  // ring-advance to apply. Value fields, so a snapshot taken between the load and
  // its application restores to the same cycle.
  bool echoGateLeft = false;
  bool echoGateRight = false;
  std::uint8_t echoLatchedEsa = 0;
  std::uint8_t echoLatchedEdl = 0;

  [[nodiscard]] std::uint8_t& operator[](std::size_t reg) noexcept { return regs[reg]; }
  [[nodiscard]] const std::uint8_t& operator[](std::size_t reg) const noexcept {
    return regs[reg];
  }
  [[nodiscard]] auto begin() const noexcept { return regs.begin(); }
  [[nodiscard]] auto end() const noexcept { return regs.end(); }
};

// A voice's BRR source, read from the sample directory: the start address used
// when the voice is keyed on, and the loop address jumped to when a block's end
// flag is reached.
struct BrrSource {
  std::uint16_t start = 0;
  std::uint16_t loop = 0;
};

// Reads voice source `srcn`'s four-byte directory entry from the table based at
// DIR*$100. Each entry is a little-endian start address followed by a
// little-endian loop address. Addresses wrap within the 64KB space.
[[nodiscard]] BrrSource readBrrSource(std::span<const std::uint8_t, 65536> ram,
                                      std::uint8_t dir, std::uint8_t srcn) noexcept;

// One decoded 9-byte BRR block: sixteen 15-bit samples, the two most recent
// outputs that carry as the filter history into the next block, and the block's
// loop/end flags (header bit 0 = end, header bit 1 = loop). endBlock marks the
// codes that stop the sample (End+Mute and End+Loop); loopBlock distinguishes
// End+Loop from End+Mute and is meaningful only when endBlock is set.
struct BrrBlock {
  std::array<std::int16_t, 16> samples{};
  std::int16_t last = 0;    // sample 15 — becomes `old` for the next block
  std::int16_t prev = 0;    // sample 14 — becomes `older` for the next block
  bool endBlock = false;
  bool loopBlock = false;
};

// Decodes one 9-byte BRR block (byte 0 is the header: shift 7-4, filter 3-2,
// loop/end 1-0; bytes 1-8 hold two signed nibbles each). `old` and `older` are
// the two previous 15-bit outputs the filter reads — zero for a sample's first
// block. Every sample is clamped to signed 16 bits then clipped to signed 15, so
// the documented overflow glitches emerge exactly.
[[nodiscard]] BrrBlock decodeBrrBlock(std::span<const std::uint8_t, 9> block,
                                      std::int16_t old, std::int16_t older) noexcept;

// Interpolates a window at an 8-bit index (pitch counter bits 11-4) through
// the S-DSP's 4-point Gaussian kernel, in the hardware's exact arithmetic.
// Each tap is (gauss * sample) SAR 10 over the transcribed 512-entry hardware
// table. The additions of the older and old taps run in 16 bits with no
// overflow handling — the old tap's addition can wrap, a documented hardware
// bug the kernel reproduces — while the newest tap's addition saturates to
// -8000h/+7FFFh. The result is shifted right once, to 15 bits.
[[nodiscard]] std::int16_t gaussInterpolate(SampleWindow window, std::uint8_t index) noexcept;

// Points voice `voice` (0-7) at its sample's start address — read live from
// DIR and VxSRCN — and primes the stream: the counter returns to position
// zero and the first four samples are decoded, so the window holds stream
// samples 3..0 as newest..oldest. The filter history enters as zeros, so a
// first block using a filter other than 0 still decodes deterministically.
// ENDX is untouched: a start block carrying the end flag sets the bit when
// the decoder leaves it, four cursor samples on.
void startVoice(DspState& dsp, std::span<const std::uint8_t, 65536> ram,
                std::size_t voice) noexcept;

// Advances voice `voice` (0-7) by one 32 kHz output sample. The pitch counter
// gains the voice's 14-bit step (VxPITCHL/H bits 0-13; bits 14-15 are stored
// but never used), and every sample position the counter passes is decoded
// through the stream — following block chaining and loop jumps, and setting
// ENDX as the decoder leaves an end block. Returns the freshly interpolated 15-bit sample, exactly as
// interpolatedSample reads it. This single-voice call reads the pitch registers
// live; the whole-DSP sample paths instead read the pair at the voice's pitch
// slots (see DspState::pitchLatch), which this call neither takes nor consumes.
std::int16_t stepVoice(DspState& dsp, std::span<const std::uint8_t, 65536> ram,
                       std::size_t voice) noexcept;

// The voice's current interpolated 15-bit sample: the Gaussian kernel over its
// window at the pitch counter's current index. Pure over the state — no
// advance, no memory access.
[[nodiscard]] std::int16_t interpolatedSample(const DspState& dsp, std::size_t voice) noexcept;

// Advances the global counter one 32 kHz sample: decrement, wrapping to 0x77FF
// when it would pass below 0.
[[nodiscard]] std::uint16_t nextGlobalCounter(std::uint16_t counter) noexcept;

// Whether the envelope/noise operation at 5-bit rate `rate` fires at this global
// counter value: (counter + offset[rate]) % period[rate] == 0. Rate 0 (period
// Infinite) never fires; rate 31 (period 1) fires every sample.
[[nodiscard]] bool envelopeRateFires(std::uint16_t counter, std::uint8_t rate) noexcept;

// Advances the DSP's per-sample global state to the next 32 kHz sample: the
// global counter and the power-on sample index. The slot schedule runs it at
// T31 after that sample's KON/KOFF poll and before voice 0's compute and the
// noise step, so those checks — and voices 1-7's in the following frame —
// read the advanced counter. The poll reads the pre-tick sample index, so the
// first sample after power-on carries index 0 (even) and polls.
void tickDspSample(DspState& dsp) noexcept;

// Generates one 32 kHz stereo output sample and advances the whole DSP by it.
// The order is the hardware's: poll KON/KOFF, then for each of the eight voices
// stream a sample, step its envelope, and fold its enveloped amplitude into the
// left/right sum through the per-voice volume; then scale the sum by the master
// volume, add the echo unit's FIR output through the echo volume, apply the mute
// gate, advance the shared noise generator, and tick the per-sample state.
//
// A voice in its post-key-on startup outputs silence and holds its envelope
// through the countdown; its stream already advances at the pitch from the
// countdown's second call on (the first performs only the start-address read),
// crossing whole sample positions while the fractional remainder is discarded,
// so the first sounding sample interpolates from index 0.
// Otherwise the voice's sample is its
// interpolated BRR output, or the shared noise level when its NON bit is set,
// and the enveloped amplitude is (sample * envelope) >> 11 — the internal
// -4000h..+3FFFh value that VxOUTX returns the high byte of and the next voice's
// PMON reads. When PMON is enabled for a voice (bits 1-7), its pitch step is
// scaled by the previous voice's amplitude; the step is not capped, but the
// counter's in-group position it is added to clamps at 7FFFh, which bounds the
// advance at four source samples per output sample and parks a position the
// clamp caught at the group's last fraction (advanceVoiceStream). Each
// channel adds (amplitude * VxVOL) >> 6 (the signed 8-bit volume with the
// BRR-dropped low bit recovered), and the sum is clamped to signed 16 bits after
// every addition. The summed mix is scaled by the signed master volume
// (sum * MVOL >> 7, truncated so the -128 product wraps); the echo output is added
// as (fir * EVOL) >> 7 with a 16-bit clamp; FLG bit 6 mutes the returned frame to
// silence while every internal mechanism keeps running.
//
// The two overloads differ only in whether the echo unit may write its buffer.
// The first takes writable RAM and runs the full unit, including the feedback
// write the echo delay line depends on. The second takes read-only RAM: the echo
// unit still reads, filters and contributes its output, but it cannot write, which
// is identical to holding FLG bit 5 set (echo writes disabled) — the buffer is a
// static loop. Callers that exercise the echo delay use the first; callers that
// only need the voice mix and never arm echo use the second.
[[nodiscard]] StereoFrame stepDspSample(DspState& dsp,
                                        std::span<std::uint8_t, 65536> ram) noexcept;
[[nodiscard]] StereoFrame stepDspSample(DspState& dsp,
                                        std::span<const std::uint8_t, 65536> ram) noexcept;

// Runs exactly one 32-clock slot of the current sample: the slot at dsp.slotCursor,
// which is then advanced. Slot T0 (the wrap) delivers the frame the previous sample
// finalized — the return holds it and `delivered` is set true — while every other
// slot returns silence with `delivered` false. The machine calls this once per
// cycle so the sample's work spreads across its 32 slots (a mid-frame register
// write is seen only if it lands before its consuming slot); a standalone caller
// loops it (stepDspSample does exactly that). The two overloads differ only in
// whether the echo unit may write its delay line, matching stepDspSample.
struct SlotResult {
  StereoFrame frame{};
  bool delivered = false;
};
SlotResult stepDspCycle(DspState& dsp, std::span<std::uint8_t, 65536> ram) noexcept;
SlotResult stepDspCycle(DspState& dsp, std::span<const std::uint8_t, 65536> ram) noexcept;

namespace detail {
// Private bridge specialization, instantiated in dsp_accuracy_unit.cpp. The
// caller dispatches once to the known slot, then keeps banks interleaved.
template<std::uint8_t Slot, bool ProcessEcho>
SlotResult stepDspCycleAtSlot(DspState& dsp,
    std::span<const std::uint8_t, 65536> ram, std::uint8_t* echoRam) noexcept;
}

// Runner extension-bank path: executes the same voice, register-visibility,
// envelope, keying, noise and slot schedule, but omits the bank-local echo
// unit. Extended banks contribute their EON sends to the native bank's one
// physical echo unit, so running another FIR/delay line here would be both
// redundant and unlike the runner's extended-hardware topology.
SlotResult stepDspVoiceCycle(DspState& dsp,
                             std::span<const std::uint8_t, 65536> ram) noexcept;

// A CPU write to DSP register `reg` through DSPDATA (a `reg` above $7F is
// ignored, as the machine ignores it). The value is
// stored; an ENDX ($7C) write stores nothing and acknowledges every end flag
// instead (a set still staged for its voice's S7 slot is left to land); a KON
// ($4C) write also arms the internal key-on the next poll consumes. A write to
// a register the DSP itself writes — VxOUTX, VxENVX, ENDX — is stamped with
// the DSP clock (DspState::cycleCount), so the DSP's own write at the voice's
// S8/S9/S7 slot in the following two cycles loses to it. The machine routes
// every DSPDATA write here; a direct `dsp[reg] = value` store neither arms nor
// stamps.
void cpuWriteDspRegister(DspState& dsp, std::uint8_t reg, std::uint8_t value) noexcept;

// Runs the KON/KOFF poll. On even-indexed samples it reads the KON ($4C) and
// KOFF ($5C) registers: a set KON bit latches internal-KON and keys the voice on
// (envelope 0, Attack, the 5-sample startup, its ENDX bit cleared, its stream
// primed), and a set KOFF bit moves the voice to Release. On odd samples it does
// nothing. Voices keyed on two samples ago clear from the internal-KON latch. A
// key-on landing on a voice still inside its silent key-on span — the five
// startup calls plus the first live compute — is absorbed at the poll right
// after the keying (countdown, stream and envelope schedule all stand), and at
// any later in-span poll re-arms the countdown and drops the envelope while the
// stream keeps the position it has walked to.
void pollKeying(DspState& dsp, std::span<const std::uint8_t, 65536> ram) noexcept;

// Keys voice `voice` (0-7) on: envelope to 0 and Attack, the 5-sample startup
// begun, its ENDX bit cleared, and its BRR stream primed from the start address.
void keyOnVoice(DspState& dsp, std::span<const std::uint8_t, 65536> ram,
                std::size_t voice) noexcept;

// Keys voice `voice` (0-7) off: the envelope enters Release, decreasing by 8 each
// sample regardless of the ADSR/GAIN settings. The stream is untouched — BRR
// decoding never stops for a keyed-off voice.
void keyOffVoice(DspState& dsp, std::size_t voice) noexcept;

// Advances voice `voice`'s envelope by one 32 kHz sample and writes ENVX ($x8,
// the level's high 7 bits). During the post-key-on startup the level holds at 0
// and the countdown decrements. Otherwise one envelope operation is applied,
// gated by the global counter and shaped by the ADSR/GAIN registers — Attack
// (+32, or +1024 at attack rate 15) to Decay when the level exceeds 0x7FF, Decay
// and Sustain as exponential decreases, the four GAIN modes, and Direct Gain.
// `brrEndMute` (a BRR End+Mute block entered this sample) forces Release and
// drops the level to 0. Returns the resulting 11-bit level.
std::uint16_t stepVoiceEnvelope(DspState& dsp, std::size_t voice, bool brrEndMute) noexcept;

}  // namespace snaggletooth
