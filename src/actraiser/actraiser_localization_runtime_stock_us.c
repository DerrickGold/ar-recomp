/* Retail US text uses the ROM's glyphs and the native message scheduler. */
#include "actraiser/actraiser_localization_runtime.h"
#include "actraiser/actraiser_localization_name_entry.h"
#include "actraiser/actraiser_localization_routes.h"
#include "actraiser/actraiser_localization_schedule.h"
#include "actraiser_game.h"
#include "save/save_system.h"

#include <string.h>

static uint64_t s_completed_name_entry;

bool ActRaiserLocalizationRuntime_BeginDialogue(
    const ActRaiserLocalizationTextObservation *observation) {
  if (!observation || !observation->serial ||
      observation->serial == s_completed_name_entry ||
      observation->map_group != g_ram[kActRaiserWram_MapGroup] ||
      observation->map_number != g_ram[kActRaiserWram_CurrentMap])
    return false;
  const ActRaiserLocalizationRoute *route =
      ActRaiserLocalizationRoute_ResolveDialogue(observation);
  if (!route || strcmp(route->semantic_id,
                       "dialogue.event.wrapper_05.call_01.source_00") != 0)
    return false;
  char native_name[kActRaiserLocalizationNameLength + 1];
  if (ActRaiserLocalizationNameEntry_CopyNativeName(
          g_ram, kActRaiserWramSize, native_name, sizeof(native_name)))
    (void)SaveSystem_SetLocalizedPlayerName(native_name, native_name);
  s_completed_name_entry = observation->serial;
  return false;
}

bool ActRaiserLocalizationRuntime_DialogueScheduled(void) { return false; }
bool ActRaiserLocalizationRuntime_PageConfirmationPending(void) { return false; }
bool ActRaiserLocalizationRuntime_ContinueDialogue(const ActRaiserLocalizationDialogueHost *host) {
  (void)host;
  return false;
}
void ActRaiserLocalizationRuntime_ScheduleByte(
    const ActRaiserLocalizationTextObservation *observation, uint8_t code,
    uint8_t text_speed, const ActRaiserLocalizationDialogueHost *host) {
  (void)observation;
  (void)code;
  (void)text_speed;
  (void)host;
}
void ActRaiserLocalizationRuntime_RevealGlyph(
    uint8_t text_speed, const ActRaiserLocalizationDialogueHost *host) {
  (void)text_speed;
  (void)host;
}
void ActRaiserLocalizationRuntime_ReturnDialogue(void) {}

void ActRaiserLocalizationRuntime_SetPresentationHost(const ArTextPresentationHost *host) {
  (void)host;
}
void ActRaiserLocalizationRuntime_SetButtonPromptHost(ArCaptureButtonPrompts capture,
                                                       void *context) {
  (void)capture;
  (void)context;
}
void ActRaiserLocalizationRuntime_SetPackHost(const ActRaiserLocalizationPackHost *host) {
  (void)host;
}
void ActRaiserLocalizationRuntime_ApplySettings(void) {}
void ActRaiserLocalizationRuntime_SetMessageSpeedMaximum(unsigned maximum) {
  (void)maximum;
}
bool ActRaiserLocalizationRuntime_NeedsFrameCapture(void) { return false; }

void ActRaiserLocalizationRuntime_CaptureFrame(
    ArLocalizationFrame *frame, uint16_t bg3_tilemap_base_words,
    uint16_t bg3_tile_base_words, const uint16_t *vram_words, size_t vram_word_count,
    const uint16_t *cgram_words, size_t cgram_word_count, bool mode7_transformed) {
  (void)bg3_tilemap_base_words;
  (void)bg3_tile_base_words;
  (void)vram_words;
  (void)vram_word_count;
  (void)cgram_words;
  (void)cgram_word_count;
  (void)mode7_transformed;
  ArLocalizationFrame_Reset(frame);
}
void ActRaiserLocalizationRuntime_AppendWorldNavigationLabel(
    ArLocalizationFrame *frame, uint16_t active_location, bool native_label_visible,
    const uint16_t *cgram_words, size_t cgram_word_count) {
  (void)frame;
  (void)active_location;
  (void)native_label_visible;
  (void)cgram_words;
  (void)cgram_word_count;
}
void ActRaiserLocalizationRuntime_Shutdown(void) {
  s_completed_name_entry = 0;
}
bool ActRaiserLocalizationRuntime_ResolveText(const char *id, ActRaiserResolvedText *text,
    char *error, size_t capacity) {
  (void)id;
  (void)text;
  (void)error;
  (void)capacity;
  return false;
}
bool ActRaiserLocalizationRuntime_BeginReadOnlyDialogue(
    ArDialogueSession *session, const char *id, const char *fallback) {
  (void)session;
  (void)id;
  (void)fallback;
  return false;
}
