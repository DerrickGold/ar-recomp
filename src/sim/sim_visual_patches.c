#include "sim/sim_visual_patches.h"

#include "byte_order.h"
#if SNESRECOMP_ROM_PAGING
#include "snesrecomp/game/runtime.h"
#endif

enum {
  /* LoROM $01:A838. The three entries are [duration, composition word], then
   * FE 01 loops back to the script base. */
  kHouseFireScriptOffset = 0xA838,
  kHouseFireFrameCount = 3,
  kHouseFireFrameBytes = 3,
  kHouseFireLoopOffset = 0xA841,
  kHouseFireScriptBytes = kHouseFireLoopOffset + 2 - kHouseFireScriptOffset,
  kHouseFireSourceDuration = 1,
  /* Four 60 Hz logic ticks per source frame gives the tiny three-frame flame
   * a readable 15 fps flicker without changing its actor-owned lifetime. */
  kHouseFireAdjustedDuration = 4,
};

static bool ApplyHouseFire(uint8_t *script) {
  static const uint16_t kHouseFireCompositions[kHouseFireFrameCount] = {
    0xDD2D, 0xDD33, 0xDD39,
  };
  /* Validate the whole loop before changing one byte. Accepting the adjusted
   * duration as well makes the operation idempotent, while any other value or
   * composition fails closed rather than guessing at a different ROM. */
  for (size_t i = 0; i < kHouseFireFrameCount; i++) {
    size_t offset = i * kHouseFireFrameBytes;
    uint8_t duration = script[offset];
    if ((duration != kHouseFireSourceDuration &&
         duration != kHouseFireAdjustedDuration) ||
        ByteOrder_ReadLe16(
            &script[offset + 1]) != kHouseFireCompositions[i])
      return false;
  }
  if (script[kHouseFireScriptBytes - 2] != 0xFE ||
      script[kHouseFireScriptBytes - 1] != 0x01)
    return false;

  for (size_t i = 0; i < kHouseFireFrameCount; i++)
    script[i * kHouseFireFrameBytes] = kHouseFireAdjustedDuration;
  return true;
}

bool SimVisualPatches_Apply(uint8_t *rom_data, size_t rom_size) {
  return rom_data && rom_size >= kHouseFireScriptOffset + kHouseFireScriptBytes &&
      ApplyHouseFire(rom_data + kHouseFireScriptOffset);
}

#if SNESRECOMP_ROM_PAGING
bool SimVisualPatches_ApplyPaged(void) {
  uint8_t script[kHouseFireScriptBytes];
  return RtlReadRom(kHouseFireScriptOffset, script, sizeof(script)) &&
      ApplyHouseFire(script) && RtlPatchRom(kHouseFireScriptOffset, script, sizeof(script));
}
#endif
