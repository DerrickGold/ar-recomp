#ifndef AR_REGIONAL_RELEASE_H
#define AR_REGIONAL_RELEASE_H
/* RegionalRelease: which retail edition of the ActRaiser cartridge an image is, and the rules
 * each edition plays by. It also names, once, the edition this program is: the campaign and the
 * save layer ask for "the program's own rules" through kArRegionalSelection_ProgramRelease
 * instead of spelling a region, without depending on the regional selection itself.
 * Phase: pure.
 * Tests: tests/regional_selection_test.c */

#include "regional/media/regional_media.h"
#include "regional/regional_rules.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A release is one retail edition of the ActRaiser cartridge: the same game sold in the US, in
 * Japan, and three times in Europe (English, German and French text). It names an image, not a
 * choice of rules: the three European editions share one rule set. The ordinals equal
 * ArRegionalMediaRelease's, so that type can become an alias of this one. */
typedef enum ArRegionalRelease {
  kArRegionalRelease_Unknown = 0, /* not one of the five retail images */
  kArRegionalRelease_US = 1,
  kArRegionalRelease_Japan = 2,
  kArRegionalRelease_EuropeEnglish = 3,
  kArRegionalRelease_Germany = 4,
  kArRegionalRelease_France = 5,
  kArRegionalRelease_Count,
} ArRegionalRelease;

/* The release whose program this recompilation runs. Every native routine it replaces or
 * calls is an address in the US program, so only a US image can be the base of a selection,
 * and a save written by this program counts its towns' lairs the US way. */
enum { kArRegionalSelection_ProgramRelease = kArRegionalRelease_US };

/* Identify the release from the cartridge header. Every SNES cartridge carries a 64-byte header
 * block at a fixed place; for this game's memory layout (LoROM) it starts at file offset 0x7FC0
 * of an image without a copier header, where the console sees it at $00:FFC0. The image is a
 * release when the 21-character title, the map-mode byte (0x20, LoROM), the destination-region
 * byte (header +0x19, seen at $FFD9) and the checksum with its complement all agree with one of
 * the five retail records. Anything else, including an image too short to hold the header
 * block, is Unknown. Reads the header only; never changes or keeps the image. */
ArRegionalRelease ArRegionalRelease_FromHeader(const uint8_t *rom, size_t size);
ArRegionalRelease ArRegionalRelease_FromHeaderBlock(const uint8_t *header, size_t size);
/* The rule source a release plays by: US for the US release, Japan for the Japanese one,
 * Europe for all three European ones; kArRegionalSource_Count (no rules) for Unknown. */
ArRegionalSource ArRegionalRelease_Rules(ArRegionalRelease release);
/* The native rules a release implies: every rule of every family in ArRegionalRules at
 * Rules(release), with the default difficulty (Normal). For the US release this is exactly
 * the rule set a new session starts with. False for Unknown, leaving out unchanged. */
bool ArRegionalRelease_NativeRules(ArRegionalRelease release, ArRegionalRules *out);
/* The donor-media package of the same edition; None for Unknown. */
ArRegionalMediaRelease ArRegionalRelease_Media(ArRegionalRelease release);

#endif
