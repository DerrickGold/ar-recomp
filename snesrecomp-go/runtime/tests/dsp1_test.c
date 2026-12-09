/* DSP-1 device contract. The protocol tests run a small program written for
 * them. The command tests need the player's DSP-1 firmware and are skipped
 * unless SNESRECOMP_DSP1_ROM names it. */
#include "snes/cart.h"
#include "snes/cart_map.h"
#include "snes/dsp1.h"
#include "snes/saveload.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

static void check(int condition, const char *message) {
    if (!condition) {
        fprintf(stderr, "runtime dsp1 contract failed: %s\n", message);
        ++failures;
    }
}

/* uPD77C25 words for the synthetic program. */
enum {
    kSrcAccA = 0x1, kSrcDr = 0x8,
    kDstAccA = 0x1, kDstDr = 0x6,
    kAluInc = 0x9,
    kJrqm = 0x0BE, kJmp = 0x100,
};
static uint32_t op_move(unsigned src, unsigned dst) { return src << 4 | dst; }
static uint32_t op_alu_a(unsigned alu) { return (uint32_t)alu << 16; }
static uint32_t jump(unsigned branch, unsigned address) {
    return 0x800000u | (uint32_t)branch << 13 | (uint32_t)address << 2;
}
static uint32_t load(unsigned immediate, unsigned dst) {
    return 0xC00000u | (uint32_t)immediate << 6 | dst;
}

static void store(uint8_t *image, int big_endian, const uint32_t *words, size_t count) {
    memset(image, 0, SR_DSP1_FIRMWARE_BYTE_COUNT);
    for (size_t i = 0; i < count; ++i) {
        uint8_t *w = image + i * 3;
        w[big_endian ? 2 : 0] = (uint8_t)words[i];
        w[1] = (uint8_t)(words[i] >> 8);
        w[big_endian ? 0 : 2] = (uint8_t)(words[i] >> 16);
    }
}

static void write16(Dsp1 *dsp, unsigned value) {
    dsp1_write(dsp, false, (uint8_t)value);
    dsp1_write(dsp, false, (uint8_t)(value >> 8));
}
static unsigned read16(Dsp1 *dsp) {
    const unsigned low = dsp1_read(dsp, false);
    return low | (unsigned)dsp1_read(dsp, false) << 8;
}

/* The program takes a word and returns it plus one. Between the two it reads
 * DR, which raises RQM while the increment is still ahead: a device that
 * resumed the host on RQM alone would return the word unchanged. */
static void test_protocol(int big_endian) {
    const uint32_t words[] = {
        /* 0 */ load(0x0000, kDstDr),           /* ask for a word */
        /* 1 */ jump(kJrqm, 1),                 /* wait for it */
        /* 2 */ op_move(kSrcDr, kDstAccA),      /* take it: RQM rises here */
        /* 3 */ op_alu_a(kAluInc),
        /* 4 */ op_move(kSrcAccA, kDstDr),      /* offer the result */
        /* 5 */ jump(kJrqm, 5),                 /* wait for the host to take it */
        /* 6 */ jump(kJmp, 0),
    };
    uint8_t image[SR_DSP1_FIRMWARE_BYTE_COUNT];
    store(image, big_endian, words, sizeof words / sizeof words[0]);

    check(dsp1_create(image, SR_DSP1_FIRMWARE_BYTE_COUNT - 1u,
                      SR_DSP1_FIRMWARE_LITTLE_ENDIAN) == NULL,
          "short firmware rejected");
    check(dsp1_create(image, SR_DSP1_FIRMWARE_BYTE_COUNT,
                      SR_DSP1_FIRMWARE_DETECT) == NULL,
          "detection rejects a program that is not a DSP-1");

    Dsp1 *dsp = dsp1_create(image, SR_DSP1_FIRMWARE_BYTE_COUNT,
                            big_endian ? SR_DSP1_FIRMWARE_BIG_ENDIAN
                                       : SR_DSP1_FIRMWARE_LITTLE_ENDIAN);
    check(dsp != NULL, "synthetic firmware accepted");
    if (dsp == NULL) return;
    check((dsp1_read(dsp, true) & 0x80u) != 0u, "RQM set while the program waits");
    write16(dsp, 0x1233u);
    check((dsp1_read(dsp, true) & 0x80u) != 0u, "result offered synchronously");
    check(read16(dsp) == 0x1234u, "the program finished before the host resumed");
    write16(dsp, 0xFFFFu);
    check(read16(dsp) == 0x0000u, "second exchange");
    dsp1_write(dsp, true, 0x55u);
    write16(dsp, 0x00FFu);
    check(read16(dsp) == 0x0100u, "a status-port write reaches nothing");
    check(!dsp1_stalled(dsp), "no stall");
    check(dsp1_cycle_count(dsp) > 0u, "cycles counted");

    dsp1_write(dsp, false, 0x77u);          /* half a word, then reset */
    dsp1_reset(dsp);
    write16(dsp, 0x0001u);
    check(read16(dsp) == 0x0002u, "reset restarts the exchange");
    dsp1_free(dsp);
}

static void echo_image(uint8_t *image) {
    const uint32_t words[] = {
        load(0x0000, kDstDr), jump(kJrqm, 1), op_move(kSrcDr, kDstAccA),
        op_alu_a(kAluInc), op_move(kSrcAccA, kDstDr), jump(kJrqm, 5), jump(kJmp, 0),
    };
    store(image, 0, words, sizeof words / sizeof words[0]);
}

static Cart *hirom_cart(int ram_size) {
    static uint8_t rom[0x10000];
    memset(rom, 0xA5, sizeof rom);
    Cart *cart = cart_init(NULL);
    cart_load(cart, SR_CART_MAPPING_HIROM, rom, (int)sizeof rom, ram_size);
    return cart;
}

/* Snapshot stream for the legacy (raw bytes) save/load contract. */
static uint8_t s_stream[4096];
static size_t s_stream_at;
static int s_stream_loading;
static void stream(SaveLoadInfo *info, void *data, size_t size) {
    (void)info;
    if (s_stream_at + size > sizeof s_stream) { ++failures; return; }
    if (s_stream_loading) memcpy(data, s_stream + s_stream_at, size);
    else memcpy(s_stream + s_stream_at, data, size);
    s_stream_at += size;
}

/* The chip answers $00-$1F/$80-$9F:$6000-$7FFF on a HiROM board; save RAM keeps
 * $20-$3F/$A0-$BF and ROM is untouched. */
static void test_cart_window(void) {
    uint8_t image[SR_DSP1_FIRMWARE_BYTE_COUNT];
    echo_image(image);
    Cart *cart = hirom_cart(0x800);

    check(!cart_attach_dsp1(cart, image, sizeof image),
          "a program that is not a DSP-1 is not attached");
    check(cart->chip == SR_CART_CHIP_NONE, "a refused image leaves the board plain");
    cart_write(cart, 0x00, 0x6000, 0x11);
    check(cart_read(cart, 0x00, 0x6000) == 0x11, "plain HiROM: save RAM at $00:6000");

    check(cart_attach_dsp1_device(cart, dsp1_create(image, sizeof image,
                                                    SR_DSP1_FIRMWARE_LITTLE_ENDIAN)),
          "device attached");
    check((cart_read(cart, 0x00, 0x7000) & 0x80u) != 0u, "status register at $7000");
    check((cart_read(cart, 0x9F, 0x7FFF) & 0x80u) != 0u, "status register mirrors");
    cart_write(cart, 0x00, 0x6000, 0x33);
    cart_write(cart, 0x80, 0x6001, 0x12);       /* any $6xxx address is DR */
    check(cart_read(cart, 0x1F, 0x6FFF) == 0x34 && cart_read(cart, 0x00, 0x6000) == 0x12,
          "data register exchange through the bus");
    cart_write(cart, 0x00, 0x7000, 0xFF);       /* SR is read-only */

    cart_write(cart, 0x20, 0x6000, 0x5A);
    cart_write(cart, 0xBF, 0x7FFF, 0xC3);
    check(cart_read(cart, 0x20, 0x6000) == 0x5A && cart_read(cart, 0x3F, 0x7FFF) == 0xC3,
          "save RAM keeps $20-$3F/$A0-$BF");
    check(cart_read(cart, 0x00, 0x8000) == 0xA5 && cart_read(cart, 0xC0, 0x6000) == 0xA5,
          "ROM windows unchanged");

    /* Save with a result waiting, take it, then load and take it again. */
    cart_write(cart, 0x00, 0x6000, 0xFF);
    cart_write(cart, 0x00, 0x6000, 0x00);
    SaveLoadInfo info = {.func = stream, .saving = true};
    s_stream_at = 0; s_stream_loading = 0;
    cart_saveload(cart, &info);
    const size_t saved = s_stream_at;
    check(saved > 0x800u, "the chip adds its state after the save RAM");
    check(cart_read(cart, 0x00, 0x6000) == 0x00 && cart_read(cart, 0x00, 0x6000) == 0x01,
          "result before the load");
    info.saving = false;
    s_stream_at = 0; s_stream_loading = 1;
    cart_saveload(cart, &info);
    check(s_stream_at == saved, "load consumes what the save wrote");
    check(cart_read(cart, 0x00, 0x6000) == 0x00 && cart_read(cart, 0x00, 0x6000) == 0x01,
          "the loaded chip offers the same result");

    cart_write(cart, 0x00, 0x6000, 0x77);       /* half a word */
    cart_reset(cart);
    cart_write(cart, 0x00, 0x6000, 0x01);
    cart_write(cart, 0x00, 0x6000, 0x00);
    check(cart_read(cart, 0x00, 0x6000) == 0x02, "console reset reaches the chip");
    cart_free(cart);
}

/* A DSP-1 board with no firmware reads zero from the chip and keeps its RAM. */
static void test_missing_firmware(void) {
    Cart *cart = hirom_cart(0x800);
    cart_set_chip(cart, SR_CART_CHIP_DSP1);
    cart_write(cart, 0x00, 0x6000, 0x99);
    check(cart_read(cart, 0x00, 0x6000) == 0u && cart_read(cart, 0x00, 0x7000) == 0u,
          "chip window reads zero without firmware");
    cart_write(cart, 0x20, 0x6000, 0x42);
    check(cart_read(cart, 0x20, 0x6000) == 0x42, "save RAM still answers");
    SaveLoadInfo info = {.func = stream, .saving = true};
    s_stream_at = 0; s_stream_loading = 0;
    cart_saveload(cart, &info);
    check(s_stream_at == 0x800u, "no chip state without a chip");
    cart_free(cart);

    Cart *lorom = cart_init(NULL);
    static uint8_t rom[0x8000];
    cart_load(lorom, SR_CART_MAPPING_LOROM, rom, (int)sizeof rom, 0);
    uint8_t image[SR_DSP1_FIRMWARE_BYTE_COUNT];
    echo_image(image);
    check(!cart_attach_dsp1_device(lorom, dsp1_create(image, sizeof image,
                                                      SR_DSP1_FIRMWARE_LITTLE_ENDIAN)),
          "LoROM DSP-1 boards are refused until they are mapped");
    cart_free(lorom);
}

/* A program that never waits again is bounded and reported. */
static void test_stall(void) {
    const uint32_t words[] = {jump(kJmp, 0)};
    uint8_t image[SR_DSP1_FIRMWARE_BYTE_COUNT];
    store(image, 0, words, 1u);
    Dsp1 *dsp = dsp1_create(image, SR_DSP1_FIRMWARE_BYTE_COUNT,
                            SR_DSP1_FIRMWARE_LITTLE_ENDIAN);
    check(dsp != NULL && dsp1_stalled(dsp), "runaway program reported");
    dsp1_free(dsp);
}

static void command(Dsp1 *dsp, uint8_t number, const int16_t *in, unsigned in_count,
                    int16_t *out, unsigned out_count) {
    dsp1_write(dsp, false, number);
    for (unsigned i = 0; i < in_count; ++i) write16(dsp, (uint16_t)in[i]);
    for (unsigned i = 0; i < out_count; ++i) out[i] = (int16_t)read16(dsp);
}

static void test_firmware(const char *path) {
    uint8_t image[SR_DSP1_FIRMWARE_BYTE_COUNT];
    FILE *file = fopen(path, "rb");
    const size_t size = file ? fread(image, 1u, sizeof image, file) : 0u;
    if (file) fclose(file);
    check(size == sizeof image, "firmware file is 8192 bytes");
    if (size != sizeof image) return;
    Dsp1 *dsp = dsp1_create(image, sizeof image, SR_DSP1_FIRMWARE_DETECT);
    check(dsp != NULL, "firmware layout detected");
    if (dsp == NULL) return;
    int16_t out[2];

    command(dsp, 0x00, (const int16_t[]){0x4000, 0x2000}, 2u, out, 1u);
    check(out[0] == 0x1000, "00 multiply: 0.5 * 0.25");
    command(dsp, 0x00, (const int16_t[]){-12345, 23456}, 2u, out, 1u);
    check(out[0] == -8837, "00 multiply: signed");
    command(dsp, 0x04, (const int16_t[]){0x2000, 0x4000}, 2u, out, 2u);
    check(out[0] == 11585 && out[1] == 11585, "04 triangle: 45 degrees");
    command(dsp, 0x04, (const int16_t[]){0x4000, 0x7FFF}, 2u, out, 2u);
    check(out[0] >= 32766 && out[1] == 0, "04 triangle: 90 degrees");
    command(dsp, 0x10, (const int16_t[]){0x4000, 0}, 2u, out, 2u);
    check(out[0] == 0x7FFF && out[1] == 1, "10 inverse: 1 / 0.5");
    command(dsp, 0x08, (const int16_t[]){3000, 4000, 0}, 3u, out, 2u);
    check(((uint32_t)(uint16_t)out[1] << 16 | (uint16_t)out[0]) == 50000000u,
          "08 radius: (x^2 + y^2 + z^2) * 2");
    command(dsp, 0x18, (const int16_t[]){3000, 4000, 0, 5000}, 4u, out, 1u);
    check(out[0] == 0, "18 range: on the sphere");
    check(!dsp1_stalled(dsp), "firmware never stalls");
    printf("dsp1 firmware commands ok (%llu chip cycles)\n",
           (unsigned long long)dsp1_cycle_count(dsp));
    dsp1_free(dsp);
}

int main(void) {
    test_protocol(0);
    test_protocol(1);
    test_stall();
    test_cart_window();
    test_missing_firmware();
    const char *firmware = getenv("SNESRECOMP_DSP1_ROM");
    if (firmware != NULL && firmware[0] != '\0') test_firmware(firmware);
    else printf("dsp1 firmware commands skipped: set SNESRECOMP_DSP1_ROM\n");
    if (failures != 0) return 1;
    printf("runtime dsp1 contract ok\n");
    return 0;
}
