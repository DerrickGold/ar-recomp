#ifndef AR_INSTRUMENT_REPLACEMENTS_H
#define AR_INSTRUMENT_REPLACEMENTS_H
/* Instrument packs: replace the samples the original sound driver plays its
 * music with, while the driver keeps playing. Entries come from
 * [instrument:<name>] sections of game-assets/mods-active.ini (written by the
 * Builder from the active instrument pack) and game-assets/manifest.ini
 * (hand-authored). Each names the original sample by identity and a mono
 * 16-bit WAV to play in its place.
 *
 * "Enhanced music" (g_settings.music_replacements) switches instrument packs
 * together with replacement recordings. A song with an active recording plays
 * the recording; the pack covers every other song.
 *
 * Spec: development/specs/ar-recomp-instrument-packs.md
 * Phase: session. Tests: tests/instrument_manifest_test.c */
#include <stdbool.h>
#include <stdint.h>

#include "snesrecomp/runner/base.h"
#include "snesrecomp/runner/sample_replacement.h"

/* Parses both files (either may be absent), loads the WAVs and stages the
 * set. Returns the number of replacement entries staged. */
int InstrumentReplacements_LoadWithOverlay(const char *manifest_path,
                                           const char *overlay_path);
/* The runner whose sound chip receives the set; NULL detaches. */
void InstrumentReplacements_BindRunner(SrRunnerHandle *runner);
/* Re-evaluates the Enhanced music switch. */
void InstrumentReplacements_ApplySetting(void);
/* Hands a staged change to the sound chip once the runner is available. */
void InstrumentReplacements_FrameTick(void);
void InstrumentReplacements_Shutdown(void);

/* The staged entries, for tests and diagnostics. */
const SrSampleReplacement *InstrumentReplacements_Entries(int *count);

#endif
