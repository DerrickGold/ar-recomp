/* Unit tests for the instrument pack manifest loader: section parsing, WAV
 * validation, bus scope, pitch step and the Enhanced music switch. Links
 * instrument_replacements.c against a recording runner stub — no SDL, no
 * sound chip. The chip side is covered by the runtime's dsp_test.c. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/settings.h"
#include "replacements/instrument_replacements.h"
#include "snesrecomp/runner/api.h"

static int s_failures;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__,       \
              #cond);                                                        \
      s_failures++;                                                          \
    }                                                                        \
  } while (0)

Settings g_settings;

static uint32_t s_configured_count;
static unsigned s_configure_calls;

static SrResult Configure(SrRunnerHandle *runner,
                          const SrSampleReplacementSet *set) {
  (void)runner;
  s_configured_count = set->count;
  ++s_configure_calls;
  return SR_RESULT_OK;
}

const SnesRunnerApi *sr_runner_get_api(uint32_t requested_abi_version) {
  static SnesRunnerApi api;
  (void)requested_abi_version;
  api.struct_size = sizeof(api);
  api.capabilities = SR_RUNNER_CAP_AUDIO_SAMPLE_REPLACEMENT;
  api.configure_sample_replacements = Configure;
  return &api;
}

static void TempPath(const char *name, char *out, size_t size) {
  const char *dir = getenv("TMPDIR");
  snprintf(out, size, "%s/%s", dir ? dir : "/tmp", name);
}

static void WriteText(const char *path, const char *body) {
  FILE *file = fopen(path, "w");
  if (!file) exit(1);
  fputs(body, file);
  fclose(file);
}

static void Put16(FILE *file, unsigned value) {
  fputc(value & 0xff, file);
  fputc((value >> 8) & 0xff, file);
}

static void Put32(FILE *file, unsigned long value) {
  Put16(file, (unsigned)(value & 0xffff));
  Put16(file, (unsigned)(value >> 16));
}

static void WriteWav(const char *path, unsigned rate, unsigned channels,
                     unsigned frames) {
  FILE *file = fopen(path, "wb");
  const unsigned long bytes = (unsigned long)frames * channels * 2u;
  if (!file) exit(1);
  fwrite("RIFF", 1, 4, file);
  Put32(file, 36u + bytes);
  fwrite("WAVEfmt ", 1, 8, file);
  Put32(file, 16u);
  Put16(file, 1u);
  Put16(file, channels);
  Put32(file, rate);
  Put32(file, (unsigned long)rate * channels * 2u);
  Put16(file, channels * 2u);
  Put16(file, 16u);
  fwrite("data", 1, 4, file);
  Put32(file, bytes);
  for (unsigned i = 0; i < frames * channels; ++i) Put16(file, 1000u + i);
  fclose(file);
}

int main(void) {
  char manifest[512], mono[512], stereo[512];
  const SrSampleReplacement *entries;
  int count = 0;
  SrRunnerHandle *runner = (SrRunnerHandle *)&s_failures;

  TempPath("ar-instrument-test.ini", manifest, sizeof(manifest));
  TempPath("ar-instrument-mono.wav", mono, sizeof(mono));
  TempPath("ar-instrument-stereo.wav", stereo, sizeof(stereo));
  WriteWav(mono, 16000u, 1u, 100u);
  WriteWav(stereo, 32000u, 2u, 100u);
  WriteText(manifest,
      "[music:ignored]\nsrc = 1A:94B8\n"
      "[instrument:organ]\n"
      "ids = 0123456789abcdef, fedcba9876543210\n"
      "file = ar-instrument-mono.wav\n"
      "native_root_key = 72\nroot_key = 60\n"
      "loop_start = 10\nloop_end = 90\ngain = 50\nbank = song\n"
      "[instrument:bass]\n"
      "ids = 00000000000000aa\nfile = ar-instrument-mono.wav\n"
      "bank = common\ninterpolation = gaussian\n"
      "[instrument:everything]\n"
      "ids = 00000000000000bb\nfile = ar-instrument-mono.wav\nscope = all\n"
      "[instrument:stereo]\n"
      "ids = 00000000000000cc\nfile = ar-instrument-stereo.wav\n"
      "[instrument:missing]\n"
      "ids = 00000000000000dd\nfile = ar-instrument-absent.wav\n"
      "[instrument:badloop]\n"
      "ids = 00000000000000ee\nfile = ar-instrument-mono.wav\n"
      "loop_start = 50\nloop_end = 500\n"
      "[instrument:badid]\n"
      "ids = 12345\nfile = ar-instrument-mono.wav\n");

  g_settings.music_replacements = true;
  CHECK(InstrumentReplacements_LoadWithOverlay(manifest, NULL) == 4);
  entries = InstrumentReplacements_Entries(&count);
  CHECK(count == 4);
  if (count == 4) {
    /* One section, two identities, one shared buffer. */
    CHECK(entries[0].identity == UINT64_C(0x0123456789abcdef));
    CHECK(entries[1].identity == UINT64_C(0xfedcba9876543210));
    CHECK(entries[0].frames == entries[1].frames);
    CHECK(entries[0].frame_count == 100u);
    CHECK(entries[0].loop_start == 10u && entries[0].loop_end == 90u);
    CHECK(entries[0].frames[0] == 500); /* 1000 at 50% gain */
    /* 16 kHz file, one octave below the original: 0.5 * 2 = 1 frame/sample. */
    CHECK(llabs((long long)entries[0].step_q32 - (1ll << 32)) < 16);
    CHECK(entries[0].bus_mask == (SR_SAMPLE_REPLACEMENT_BUS_MUSIC |
                                  SR_SAMPLE_REPLACEMENT_BUS_UNCLASSIFIED));
    /* Common-bank samples are shared with effects: labelled music only. */
    CHECK(entries[2].identity == 0xaau);
    CHECK(entries[2].bus_mask == SR_SAMPLE_REPLACEMENT_BUS_MUSIC);
    CHECK(entries[2].interpolation ==
          SR_SAMPLE_REPLACEMENT_INTERPOLATION_GAUSSIAN);
    CHECK(entries[2].loop_end == 0u);
    /* No root keys: the file plays at its own rate relation. */
    CHECK(llabs((long long)entries[2].step_q32 - (1ll << 31)) < 16);
    CHECK(entries[3].bus_mask == SR_SAMPLE_REPLACEMENT_BUS_ALL);
  }

  /* Nothing reaches the chip until a runner is bound. */
  CHECK(s_configure_calls == 0u);
  InstrumentReplacements_BindRunner(runner);
  CHECK(s_configure_calls == 1u && s_configured_count == 4u);
  InstrumentReplacements_FrameTick();
  CHECK(s_configure_calls == 1u);

  /* Enhanced music switches the pack off and on. */
  g_settings.music_replacements = false;
  InstrumentReplacements_ApplySetting();
  CHECK(s_configure_calls == 2u && s_configured_count == 0u);
  g_settings.music_replacements = true;
  InstrumentReplacements_ApplySetting();
  CHECK(s_configure_calls == 3u && s_configured_count == 4u);

  InstrumentReplacements_Shutdown();
  CHECK(s_configured_count == 0u);
  InstrumentReplacements_BindRunner(NULL);
  remove(manifest);
  remove(mono);
  remove(stereo);
  if (s_failures) {
    fprintf(stderr, "instrument manifest: %d failure(s)\n", s_failures);
    return 1;
  }
  puts("instrument manifest: PASS");
  return 0;
}
