#ifndef AR_ACTRAISER_LOCALIZATION_RUNTIME_H
#define AR_ACTRAISER_LOCALIZATION_RUNTIME_H

#include <stddef.h>
#include <stdint.h>

#include "localization/localization_frame.h"
#include "localization/language_pack.h"
#include "localization/text_presentation.h"
#include "actraiser/actraiser_localization_resolved_text.h"
#include "localization/dialogue_session.h"
#include "localization/button_prompt.h"

#define ACTRAISER_LOCALIZATION_PACK_HOST_ABI_VERSION UINT32_C(2)

/* Host-owned pack storage policy. The runtime copies this binding and the
 * native manifest locator; the I/O context remains borrowed through Shutdown.
 * Desktop files are one adapter, not a requirement of the game integration. */
typedef struct ActRaiserLocalizationPackHost {
  size_t struct_size;
  uint32_t abi_version;
  ArLanguagePackIo io;
  const char *native_manifest;
  bool require_v2;
  void *context;
  /* Called synchronously on the game/host thread before loading any v1 script.
   * The host explains upgrading and may request exit. Continuing selects ROM
   * text for this attempted selection without changing saved preferences. */
  void (*legacy_pack)(void *context, const char *manifest,
                      const ArLanguagePackMetadata *metadata, bool native);
} ActRaiserLocalizationPackHost;

/* Game-thread adapter. Persisted localization settings select native/enhanced
 * presentation and font style, and name the selected pack by package ID from
 * the installed-pack catalog (see localization/pack_discovery.h).
 * AR_LOCALIZATION_PACK remains as a development override that points directly
 * at one manifest, bypassing discovery; the native enhanced source is loaded
 * separately. */
/* The copied host/context must remain valid through runtime shutdown (which
 * retires its font registrations). Only replace/detach it after Shutdown;
 * the binding itself survives that reset. Untouched native mode never calls
 * it. An absent/incompatible host rejects enhanced activation. */
void ActRaiserLocalizationRuntime_SetPresentationHost(
    const ArTextPresentationHost *host);
/* Bind only while the runtime is shut down. NULL detaches the host. An invalid
 * binding leaves enhanced localization unavailable rather than falling back
 * to process environment variables or the current working directory. */
/* The host captures device/binding names on the game thread. The callback
 * survives Shutdown, like the other host bindings; NULL detaches it. */
void ActRaiserLocalizationRuntime_SetButtonPromptHost(ArCaptureButtonPrompts capture,
                                                       void *context);
void ActRaiserLocalizationRuntime_SetPackHost(
    const ActRaiserLocalizationPackHost *host);
/* Resolve source changes synchronously before the overlay saves preferences.
 * Failed activation restores the previous content/presentation settings. */
void ActRaiserLocalizationRuntime_ApplySettings(void);
/* Captured game-side selector geometry, independent of the pack's locale.
 * Does not initialize fonts or load packs in untouched native mode. */
void ActRaiserLocalizationRuntime_SetMessageSpeedMaximum(unsigned maximum);
/* A native-only session has no enhanced frame or dialogue feedback to capture. */
bool ActRaiserLocalizationRuntime_NeedsFrameCapture(void);
/* `mode7_transformed` says the Mode 7 layer is being presented rotated or
 * scaled rather than flat. The title screen's lettering lives inside that
 * layer, so a flat screen-space replacement only stands in for it while the
 * layer is untransformed; once the game spins the title away, the letters go
 * with it and the replacement must go too. */
void ActRaiserLocalizationRuntime_CaptureFrame(
    ArLocalizationFrame *frame, uint16_t bg3_tilemap_base_words,
    uint16_t bg3_tile_base_words,
    const uint16_t *vram_words, size_t vram_word_count,
    const uint16_t *cgram_words, size_t cgram_word_count,
    bool mode7_transformed);
/* Adds the independently captured world-navigation OBJ label after the core
 * localization frame has been configured. The native glyph range remains the
 * fallback when no record can be published. */
void ActRaiserLocalizationRuntime_AppendWorldNavigationLabel(
    ArLocalizationFrame *frame, uint16_t active_location,
    bool native_label_visible,
    const uint16_t *cgram_words, size_t cgram_word_count);
void ActRaiserLocalizationRuntime_Shutdown(void);
/* Feature owners resolve semantic text without borrowing pack/runtime state. */
bool ActRaiserLocalizationRuntime_ResolveText(
    const char *id, ActRaiserResolvedText *text, char *error, size_t capacity);
/* Read-only dialogue has no gameplay controls or dynamic values. Optional pack
 * text falls back to the caller's wording, through the same dialogue session. */
bool ActRaiserLocalizationRuntime_BeginReadOnlyDialogue(
    ArDialogueSession *session, const char *id, const char *fallback);

#endif /* AR_ACTRAISER_LOCALIZATION_RUNTIME_H */
