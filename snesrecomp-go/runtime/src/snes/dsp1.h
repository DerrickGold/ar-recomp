#ifndef SNES_DSP1_H
#define SNES_DSP1_H

/* The DSP-1 cartridge coprocessor: a NEC uPD77C25 running a program image the
 * player supplies. This runtime does not contain or distribute that image.
 *
 * The device answers synchronously. Games rarely poll the status register
 * and rely on the chip being faster than the CPU, so every host access runs
 * the program until it is parked in its wait-for-host loop again. No chip
 * clock is modelled. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dsp1 Dsp1;

enum { SR_DSP1_FIRMWARE_BYTE_COUNT = 8192 };

typedef enum SrDsp1FirmwareLayout {
    /* 2048 program words of 24 bits, then 1024 data words of 16 bits, each
     * little-endian. */
    SR_DSP1_FIRMWARE_LITTLE_ENDIAN = 0,
    /* The same words stored most significant byte first. */
    SR_DSP1_FIRMWARE_BIG_ENDIAN = 1,
    /* Try both and keep the one whose program multiplies correctly through
     * DSP-1 command 00. Use this for a player's DSP-1 or DSP-1B dump. */
    SR_DSP1_FIRMWARE_DETECT = 2,
} SrDsp1FirmwareLayout;

/* Returns NULL when the image has the wrong size, memory is unavailable, or
 * detection finds no layout that answers command 00. The image is copied. */
Dsp1 *dsp1_create(const uint8_t *firmware, size_t firmware_byte_size,
                  SrDsp1FirmwareLayout layout);
/* A device that runs a program translated ahead of time (v2regen dsp1) instead
 * of interpreting an image, so it needs no firmware. Passing the image the
 * program was translated from as well runs the interpreter beside it: the
 * interpreter answers the cartridge, and every access compares the whole chip
 * state and the cycle count of the two. `layout` describes the check image.
 * Returns NULL for a malformed program, or when the check image does not run. */
struct SrDsp1Program;
Dsp1 *dsp1_create_translated(const struct SrDsp1Program *program,
                             const uint8_t *check_firmware,
                             size_t firmware_byte_size,
                             SrDsp1FirmwareLayout layout);
void dsp1_free(Dsp1 *dsp);

/* The chip's RST line, then the program runs to its first wait for the host. */
void dsp1_reset(Dsp1 *dsp);

/* The cartridge's two ports. `status` is the board's register select: clear
 * for the data register, set for the status register's high byte. A write to
 * the status register reaches nothing. */
uint8_t dsp1_read(Dsp1 *dsp, bool status);
void dsp1_write(Dsp1 *dsp, bool status, uint8_t value);

/* True once the program failed to return to a wait for the host within the
 * per-access cycle budget. The device keeps answering from the chip's state. */
bool dsp1_stalled(const Dsp1 *dsp);

/* For a device created with a check image: whether the translated program and
 * the interpreter ever disagreed (reported once on stderr), and how many
 * accesses were compared. */
bool dsp1_diverged(const Dsp1 *dsp);
uint64_t dsp1_checked_accesses(const Dsp1 *dsp);

/* The chip's whole state through the snapshot primitives. The program image is
 * not part of it: a snapshot loads into a device created from the same image. */
struct SaveLoadInfo;
void dsp1_saveload(Dsp1 *dsp, struct SaveLoadInfo *info);

/* The entry points the cartridge needs, as data. The cartridge reaches an
 * attached chip through this table and names none of these functions itself,
 * so a program that never attaches a DSP-1 links without this unit: only the
 * cart_attach_dsp1 functions refer to it. */
typedef struct Dsp1Ops {
    void (*free)(Dsp1 *dsp);
    void (*reset)(Dsp1 *dsp);
    uint8_t (*read)(Dsp1 *dsp, bool status);
    void (*write)(Dsp1 *dsp, bool status, uint8_t value);
    void (*saveload)(Dsp1 *dsp, struct SaveLoadInfo *info);
} Dsp1Ops;
extern const Dsp1Ops g_dsp1_ops;


/* Chip cycles (one instruction each) executed since creation. */
uint64_t dsp1_cycle_count(const Dsp1 *dsp);

#ifdef __cplusplus
}
#endif

#endif
