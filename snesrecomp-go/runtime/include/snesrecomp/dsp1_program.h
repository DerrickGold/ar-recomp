#ifndef SNESRECOMP_DSP1_PROGRAM_H
#define SNESRECOMP_DSP1_PROGRAM_H

/* A uPD77C25 program translated to C ahead of time (v2regen dsp1).
 *
 * The translation is a function of the player's firmware image, like generated
 * game code is a function of the ROM: it is built locally and never shipped by
 * this project. It replaces the interpreter, not the chip: the function runs
 * the same instructions over the same state, from one wait for the host to the
 * next, so the cartridge handshake is unchanged and a snapshot taken under the
 * interpreter loads under the translation and back. */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The chip's state, field for field what the interpreter keeps. */
typedef struct SrUpd77c25State {
    uint32_t product;   /* K*L*2, as last computed */
    uint16_t pc;        /* 11 bits */
    uint16_t rp;        /* 10 bits: data ROM pointer */
    uint16_t stack[4];
    uint16_t k, l;
    uint16_t acc_a, acc_b;
    uint16_t tr, trb;
    uint16_t sr;
    uint16_t dr;
    uint16_t ram[256];
    uint8_t dp;
    uint8_t sp;         /* 2 bits */
    uint8_t flag_a, flag_b;
    /* Not chip state: the run's bookkeeping. */
    uint8_t stalled;    /* the program did not reach a wait within the budget */
    uint64_t cycles;    /* instructions executed */
} SrUpd77c25State;

enum {
    SR_UPD77C25_FLAG_S1 = 0x20,
    SR_UPD77C25_FLAG_S0 = 0x10,
    SR_UPD77C25_FLAG_C = 0x08,
    SR_UPD77C25_FLAG_Z = 0x04,
    SR_UPD77C25_FLAG_OV1 = 0x02,
    SR_UPD77C25_FLAG_OV0 = 0x01,

    SR_UPD77C25_SR_RQM = 0x8000,
    SR_UPD77C25_SR_DRS = 0x1000,
    SR_UPD77C25_SR_DRC = 0x0400,
    /* The bits a program's own write to SR can change. */
    SR_UPD77C25_SR_WRITABLE = 0x6f83,

    /* Backward jumps, calls and returns allowed between two waits. */
    SR_UPD77C25_TRANSFER_BUDGET = 1 << 18
};

typedef struct SrDsp1Program {
    uint32_t struct_size;
    /* Runs from state->pc until the program waits for the host: RQM set at a
     * jump-on-RQM that goes backward or to itself. Sets state->stalled and
     * returns when the transfer budget runs out first. */
    void (*run)(SrUpd77c25State *state);
    /* SHA-256 of the image the program was translated from, as hex. */
    const char *image_sha256;
} SrDsp1Program;

/* Flag bytes, as the chip forms them. */
static inline uint8_t sr_upd77c25_logical_flags(uint16_t result, unsigned carry) {
    uint8_t flags = 0;
    if (result & 0x8000u) flags |= SR_UPD77C25_FLAG_S1 | SR_UPD77C25_FLAG_S0;
    if (carry) flags |= SR_UPD77C25_FLAG_C;
    if (result == 0) flags |= SR_UPD77C25_FLAG_Z;
    return flags;
}

static inline uint8_t sr_upd77c25_arithmetic_flags(uint8_t before, uint16_t result,
                                                   unsigned carry, unsigned overflow) {
    uint8_t flags = (uint8_t)(before & (SR_UPD77C25_FLAG_S1 | SR_UPD77C25_FLAG_OV1));
    if (result & 0x8000u) flags |= SR_UPD77C25_FLAG_S0;
    if (carry) flags |= SR_UPD77C25_FLAG_C;
    if (result == 0) flags |= SR_UPD77C25_FLAG_Z;
    if (overflow) {
        flags |= SR_UPD77C25_FLAG_OV0;
        flags = (uint8_t)(flags & ~SR_UPD77C25_FLAG_S1);
        if (result & 0x8000u) flags |= SR_UPD77C25_FLAG_S1;
        flags ^= SR_UPD77C25_FLAG_OV1;
    }
    return flags;
}

static inline uint16_t sr_upd77c25_add(uint16_t lhs, uint16_t rhs, unsigned carry_in,
                                       uint8_t *flags) {
    const unsigned sum = (unsigned)lhs + (unsigned)rhs + carry_in;
    const uint16_t result = (uint16_t)sum;
    // The chip supplies a single carry bit. Equal operand signs can overflow
    // only when the wrapped result's sign differs from the operands' sign.
    const unsigned overflow = (~(lhs ^ rhs) & (lhs ^ result) & 0x8000u) != 0;
    *flags = sr_upd77c25_arithmetic_flags(*flags, result, sum > 0xffffu, overflow);
    return result;
}

static inline uint16_t sr_upd77c25_subtract(uint16_t lhs, uint16_t rhs, unsigned borrow_in,
                                            uint8_t *flags) {
    const int difference = (int)lhs - (int)rhs - (int)borrow_in;
    const uint16_t result = (uint16_t)difference;
    // A subtraction with a one-bit borrow can overflow only when the
    // operands' signs differ and the wrapped result's sign changes.
    const unsigned overflow = ((lhs ^ rhs) & (lhs ^ result) & 0x8000u) != 0;
    *flags = sr_upd77c25_arithmetic_flags(*flags, result, difference < 0, overflow);
    return result;
}

static inline uint32_t sr_upd77c25_product(uint16_t k, uint16_t l) {
    return (uint32_t)((int32_t)(int16_t)k * (int32_t)(int16_t)l) << 1;
}

/* The cartridge's two ports, with the handshake the chip gives them. */
static inline uint8_t sr_upd77c25_host_read(SrUpd77c25State *state, int status) {
    if (status) return (uint8_t)(state->sr >> 8);
    if (state->sr & SR_UPD77C25_SR_DRC) {
        state->sr = (uint16_t)(state->sr & ~SR_UPD77C25_SR_RQM);
        return (uint8_t)state->dr;
    }
    if (!(state->sr & SR_UPD77C25_SR_DRS)) {
        state->sr = (uint16_t)(state->sr | SR_UPD77C25_SR_DRS);
        return (uint8_t)state->dr;
    }
    state->sr = (uint16_t)(state->sr & ~(SR_UPD77C25_SR_DRS | SR_UPD77C25_SR_RQM));
    return (uint8_t)(state->dr >> 8);
}

static inline void sr_upd77c25_host_write(SrUpd77c25State *state, uint8_t value) {
    if (state->sr & SR_UPD77C25_SR_DRC) {
        state->dr = (uint16_t)((state->dr & 0xff00u) | value);
        state->sr = (uint16_t)(state->sr & ~SR_UPD77C25_SR_RQM);
        return;
    }
    if (!(state->sr & SR_UPD77C25_SR_DRS)) {
        state->dr = (uint16_t)((state->dr & 0xff00u) | value);
        state->sr = (uint16_t)(state->sr | SR_UPD77C25_SR_DRS);
        return;
    }
    state->dr = (uint16_t)((state->dr & 0x00ffu) | ((unsigned)value << 8));
    state->sr = (uint16_t)(state->sr & ~(SR_UPD77C25_SR_DRS | SR_UPD77C25_SR_RQM));
}

#ifdef __cplusplus
}
#endif

#endif
