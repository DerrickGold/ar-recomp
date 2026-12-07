#include "regional/session/regional_release.h"

#include "regional/regional_families.h"

#include <string.h>

/* The cartridge header block of a LoROM image without a copier header, and the fields of it
 * that identify a retail release. Offsets after kHeaderOffset are relative to the block. */
enum {
  kHeaderOffset = 0x7fc0,
  kHeaderBytes = 64,
  kTitleBytes = 21,
  kMapModeOffset = 0x15,
  kRegionOffset = 0x19,
  kComplementOffset = 0x1c,
  kChecksumOffset = 0x1e,
  kLoRomMapMode = 0x20,
  kChecksumComplement = 0xffff,
};

/* One retail edition's header identity, measured from the five repository images (whose
 * SHA-256 match the builder's release table). The stored complement is the checksum's bitwise
 * inverse, so it is checked rather than listed. */
typedef struct ReleaseHeader {
  ArRegionalRelease release;
  char title[kTitleBytes + 1];
  uint8_t region;
  uint16_t checksum;
} ReleaseHeader;
static const ReleaseHeader kReleaseHeaders[] = {
    {kArRegionalRelease_US, "ACTRAISER-USA        ", 0x01, 0x83db},
    {kArRegionalRelease_Japan, "ACTRAISER            ", 0x00, 0x25c0},
    {kArRegionalRelease_EuropeEnglish, "ACTRAISER-EUROPE ENG ", 0x02, 0x2687},
    {kArRegionalRelease_Germany, "ACTRAISER-EUROPE GRM ", 0x09, 0xcd74},
    {kArRegionalRelease_France, "ACTRAISER-EUROPE FRA ", 0x06, 0x877c},
};

static uint16_t ReadWord(const uint8_t *bytes) { return (uint16_t)(bytes[0] | bytes[1] << 8); }

ArRegionalRelease ArRegionalRelease_FromHeader(const uint8_t *rom, size_t size) {
  if (!rom || size < kHeaderOffset + kHeaderBytes) return kArRegionalRelease_Unknown;
  return ArRegionalRelease_FromHeaderBlock(rom + kHeaderOffset, size - kHeaderOffset);
}

ArRegionalRelease ArRegionalRelease_FromHeaderBlock(const uint8_t *header, size_t size) {
  if (!header || size < kHeaderBytes) return kArRegionalRelease_Unknown;
  const uint16_t checksum = ReadWord(header + kChecksumOffset);
  if (header[kMapModeOffset] != kLoRomMapMode ||
      ReadWord(header + kComplementOffset) != (uint16_t)(checksum ^ kChecksumComplement))
    return kArRegionalRelease_Unknown;
  for (size_t i = 0; i < sizeof(kReleaseHeaders) / sizeof(kReleaseHeaders[0]); ++i) {
    const ReleaseHeader *record = &kReleaseHeaders[i];
    if (!memcmp(header, record->title, kTitleBytes) && header[kRegionOffset] == record->region &&
        checksum == record->checksum)
      return record->release;
  }
  return kArRegionalRelease_Unknown;
}

ArRegionalSource ArRegionalRelease_Rules(ArRegionalRelease release) {
  switch (release) {
  case kArRegionalRelease_US:
    return kArRegionalSource_US;
  case kArRegionalRelease_Japan:
    return kArRegionalSource_Japan;
  case kArRegionalRelease_EuropeEnglish:
  case kArRegionalRelease_Germany:
  case kArRegionalRelease_France:
    return kArRegionalSource_Europe;
  default:
    return kArRegionalSource_Count;
  }
}

bool ArRegionalRelease_NativeRules(ArRegionalRelease release, ArRegionalRules *out) {
  const ArRegionalSource source = ArRegionalRelease_Rules(release);
  if (!out || source == kArRegionalSource_Count) return false;
  ArRegionalRules rules;
  memset(&rules, 0, sizeof(rules));
  /* The family inventory names every source field; the lair seeds' 24 rules share one. */
  for (unsigned family = 0; family < kArRegionalFamily_Count; ++family) {
    const ArRegionalFamily *row = ArRegionalFamilies_Get((ArRegionalFamilyId)family);
    for (unsigned rule = 0; rule < row->rules; ++rule)
      *ArRegionalFamilies_Field(&rules, (ArRegionalFamilyId)family, rule) = source;
  }
  rules.difficulty.level = kArRegionalDifficulty_Normal;
  *out = rules;
  return true;
}

ArRegionalMediaRelease ArRegionalRelease_Media(ArRegionalRelease release) {
  switch (release) {
  case kArRegionalRelease_US:
    return kArRegionalMediaRelease_US;
  case kArRegionalRelease_Japan:
    return kArRegionalMediaRelease_Japan;
  case kArRegionalRelease_EuropeEnglish:
    return kArRegionalMediaRelease_Europe;
  case kArRegionalRelease_Germany:
    return kArRegionalMediaRelease_German;
  case kArRegionalRelease_France:
    return kArRegionalMediaRelease_French;
  default:
    return kArRegionalMediaRelease_None;
  }
}
