#include "replacements/instrument_replacements.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/runtime_log.h"
#include "app/settings.h"
#include "replacements/manifest_utils.h"
#include "snesrecomp/runner/api.h"
#include "snesrecomp/support/utf8_fs.h"

enum {
  kInstrumentMaxSections = 64,
  kInstrumentMaxIds = 4,
  kInstrumentLineCapacity = 1024,
  kInstrumentPathCapacity = 1024,
  kInstrumentMaxFileBytes = 4 * 1024 * 1024,
  kInstrumentNativeRate = 32000,
};

typedef struct InstrumentSection {
  char name[48];
  char file[kInstrumentPathCapacity];
  uint64_t ids[kInstrumentMaxIds];
  int id_count;
  double native_root_key;
  double root_key;
  bool has_native_root_key;
  bool has_root_key;
  uint32_t loop_start;
  uint32_t loop_end;
  int gain_percent;
  uint8_t scope; /* 0 music, 1 sfx, 2 all */
  uint8_t interpolation;
  bool common_bank;
} InstrumentSection;

static SrSampleReplacement s_entries[kInstrumentMaxSections * kInstrumentMaxIds];
static int s_entry_count;
static int16_t *s_frames[kInstrumentMaxSections];
static int s_frame_buffer_count;
static bool s_dirty;
static bool s_pushed_enabled;
static bool s_log;
static SrRunnerHandle *s_runner;

static uint32_t ReadLe32(const uint8_t *bytes) {
  return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
      ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* Mono 16-bit PCM WAV only. Returns malloc'd frames, or NULL. */
static int16_t *LoadWav(const char *path, uint32_t *frame_count,
                        uint32_t *rate) {
  FILE *file = sr_fopen(path, "rb");
  uint8_t *bytes = NULL;
  int16_t *frames = NULL;
  long size;
  size_t offset = 12;
  bool format_ok = false;
  if (!file) return NULL;
  if (fseek(file, 0, SEEK_END) != 0 || (size = ftell(file)) < 44 ||
      size > kInstrumentMaxFileBytes || fseek(file, 0, SEEK_SET) != 0) {
    fclose(file);
    return NULL;
  }
  bytes = (uint8_t *)malloc((size_t)size);
  if (!bytes || fread(bytes, 1, (size_t)size, file) != (size_t)size) {
    fclose(file);
    free(bytes);
    return NULL;
  }
  fclose(file);
  if (memcmp(bytes, "RIFF", 4) != 0 || memcmp(bytes + 8, "WAVE", 4) != 0) {
    free(bytes);
    return NULL;
  }
  while (offset + 8 <= (size_t)size) {
    const uint8_t *chunk = bytes + offset;
    const uint32_t length = ReadLe32(chunk + 4);
    if (length > (size_t)size - offset - 8) break;
    if (!memcmp(chunk, "fmt ", 4) && length >= 16) {
      const unsigned format = chunk[8] | (chunk[9] << 8);
      const unsigned channels = chunk[10] | (chunk[11] << 8);
      const unsigned bits = chunk[22] | (chunk[23] << 8);
      *rate = ReadLe32(chunk + 12);
      format_ok = format == 1 && channels == 1 && bits == 16 &&
          *rate >= 8000 && *rate <= 96000;
    } else if (!memcmp(chunk, "data", 4)) {
      const uint32_t count = length / 2;
      if (!format_ok || count == 0) break;
      frames = (int16_t *)malloc((size_t)count * sizeof(int16_t));
      if (!frames) break;
      for (uint32_t i = 0; i < count; ++i)
        frames[i] = (int16_t)(chunk[8 + 2 * i] | (chunk[9 + 2 * i] << 8));
      *frame_count = count;
      break;
    }
    offset += 8 + (size_t)length + (length & 1u);
  }
  free(bytes);
  return frames;
}

static bool ParseIds(const char *value, InstrumentSection *section) {
  char buffer[128];
  char *token;
  char *state = NULL;
  snprintf(buffer, sizeof(buffer), "%s", value);
  section->id_count = 0;
  for (token = strtok_r(buffer, ", \t", &state); token;
       token = strtok_r(NULL, ", \t", &state)) {
    char *end = NULL;
    if (section->id_count >= kInstrumentMaxIds || strlen(token) != 16)
      return false;
    section->ids[section->id_count++] = strtoull(token, &end, 16);
    if (!end || *end) return false;
  }
  return section->id_count > 0;
}

static uint8_t BusMask(const InstrumentSection *section) {
  if (section->scope == 2) return SR_SAMPLE_REPLACEMENT_BUS_ALL;
  if (section->scope == 1) return SR_SAMPLE_REPLACEMENT_BUS_SFX;
  /* Per-song samples are only ever music, so an unlabelled voice playing one
   * is music. A common-bank sample on an unlabelled voice may be an effect. */
  return section->common_bank
      ? SR_SAMPLE_REPLACEMENT_BUS_MUSIC
      : (uint8_t)(SR_SAMPLE_REPLACEMENT_BUS_MUSIC |
                  SR_SAMPLE_REPLACEMENT_BUS_UNCLASSIFIED);
}

static void CommitSection(const InstrumentSection *section,
                          const char *manifest_path) {
  uint32_t frame_count = 0;
  uint32_t rate = 0;
  int16_t *frames;
  double step;
  if (!section->name[0]) return;
  if (section->id_count == 0 || !section->file[0]) {
    RuntimeLog_Printf("[instrument-manifest] %s: [instrument:%s] needs ids "
                      "and file — dropped\n", manifest_path, section->name);
    return;
  }
  if (s_frame_buffer_count >= kInstrumentMaxSections) return;
  frames = LoadWav(section->file, &frame_count, &rate);
  if (!frames) {
    RuntimeLog_Printf("[instrument-manifest] [instrument:%s] %s is not a "
                      "readable mono 16-bit WAV — dropped\n",
                      section->name, section->file);
    return;
  }
  if ((section->loop_end != 0 &&
       (section->loop_end > frame_count ||
        section->loop_start >= section->loop_end))) {
    RuntimeLog_Printf("[instrument-manifest] [instrument:%s] loop points do "
                      "not fit %u frames — dropped\n",
                      section->name, frame_count);
    free(frames);
    return;
  }
  if (section->gain_percent != 100) {
    for (uint32_t i = 0; i < frame_count; ++i) {
      long scaled = (long)frames[i] * section->gain_percent / 100;
      frames[i] = (int16_t)(scaled > 32767 ? 32767 :
                            scaled < -32768 ? -32768 : scaled);
    }
  }
  step = (double)rate / kInstrumentNativeRate;
  if (section->has_native_root_key && section->has_root_key)
    step *= pow(2.0, (section->native_root_key - section->root_key) / 12.0);
  s_frames[s_frame_buffer_count++] = frames;
  for (int i = 0; i < section->id_count; ++i) {
    SrSampleReplacement *entry = &s_entries[s_entry_count++];
    memset(entry, 0, sizeof(*entry));
    entry->identity = section->ids[i];
    entry->frames = frames;
    entry->frame_count = frame_count;
    entry->loop_start = section->loop_start;
    entry->loop_end = section->loop_end;
    entry->bus_mask = BusMask(section);
    entry->interpolation = section->interpolation;
    entry->step_q32 = (uint64_t)(step * 4294967296.0);
  }
  if (s_log)
    RuntimeLog_Printf("[instrument-manifest] [instrument:%s] %s (%u Hz, %u "
                      "frames, loop %u..%u, step %.4f)\n", section->name,
                      section->file, rate, frame_count, section->loop_start,
                      section->loop_end, step);
}

static void ReadManifest(const char *manifest_path) {
  FILE *file = sr_fopen(manifest_path, "r");
  InstrumentSection section;
  char line[kInstrumentLineCapacity];
  bool in_section = false;
  bool valid = false;
  if (!file) return;
  memset(&section, 0, sizeof(section));
  while (fgets(line, sizeof(line), file)) {
    char *cursor = Manifest_Trim(line);
    char *equals;
    char *key;
    char *value;
    bool ok = true;
    if (!cursor[0] || cursor[0] == '#' || cursor[0] == ';') continue;
    if (cursor[0] == '[') {
      char *close = strchr(cursor, ']');
      if (in_section && valid) CommitSection(&section, manifest_path);
      if (close) *close = 0;
      in_section = !strncmp(cursor + 1, "instrument:", 11);
      valid = in_section;
      memset(&section, 0, sizeof(section));
      section.gain_percent = 100;
      if (in_section)
        snprintf(section.name, sizeof(section.name), "%s", cursor + 12);
      continue;
    }
    if (!in_section || !valid) continue;
    equals = strchr(cursor, '=');
    if (!equals) continue;
    *equals = 0;
    key = Manifest_Trim(cursor);
    value = Manifest_Trim(equals + 1);
    if (!strcmp(key, "ids")) {
      ok = ParseIds(value, &section);
    } else if (!strcmp(key, "file")) {
      Manifest_ResolvePath(manifest_path, value, section.file,
                           sizeof(section.file));
    } else if (!strcmp(key, "native_root_key")) {
      section.native_root_key = strtod(value, NULL);
      section.has_native_root_key = true;
    } else if (!strcmp(key, "root_key")) {
      section.root_key = strtod(value, NULL);
      section.has_root_key = true;
    } else if (!strcmp(key, "loop_start")) {
      section.loop_start = (uint32_t)strtoul(value, NULL, 0);
    } else if (!strcmp(key, "loop_end")) {
      section.loop_end = (uint32_t)strtoul(value, NULL, 0);
    } else if (!strcmp(key, "gain")) {
      section.gain_percent = (int)strtol(value, NULL, 0);
      ok = section.gain_percent >= 0 && section.gain_percent <= 400;
    } else if (!strcmp(key, "scope")) {
      if (!strcmp(value, "music")) section.scope = 0;
      else if (!strcmp(value, "sfx")) section.scope = 1;
      else if (!strcmp(value, "all")) section.scope = 2;
      else ok = false;
    } else if (!strcmp(key, "interpolation")) {
      if (!strcmp(value, "cubic"))
        section.interpolation = SR_SAMPLE_REPLACEMENT_INTERPOLATION_CUBIC;
      else if (!strcmp(value, "gaussian"))
        section.interpolation = SR_SAMPLE_REPLACEMENT_INTERPOLATION_GAUSSIAN;
      else ok = false;
    } else if (!strcmp(key, "bank")) {
      if (!strcmp(value, "common")) section.common_bank = true;
      else if (!strcmp(value, "song")) section.common_bank = false;
      else ok = false;
    }
    if (!ok) {
      RuntimeLog_Printf("[instrument-manifest] %s: bad value for '%s' — "
                        "[instrument:%s] dropped\n", manifest_path, key,
                        section.name);
      valid = false;
    }
  }
  if (in_section && valid) CommitSection(&section, manifest_path);
  fclose(file);
}

static void FreeStaged(void) {
  for (int i = 0; i < s_frame_buffer_count; ++i) free(s_frames[i]);
  s_frame_buffer_count = 0;
  s_entry_count = 0;
}

/* Hands the staged set (or an empty one) to the sound chip. False when the
 * runner is not available yet. */
static bool Push(bool enabled) {
  const SnesRunnerApi *api = sr_runner_get_api(SR_RUNNER_ABI_VERSION);
  SrRunnerHandle *runner = s_runner;
  const SrSampleReplacementSet set = {
      .struct_size = SR_SAMPLE_REPLACEMENT_SET_SIZE,
      .count = enabled ? (uint32_t)s_entry_count : 0u,
      .entries = enabled && s_entry_count ? s_entries : NULL,
  };
  if (!runner || !api ||
      api->struct_size < SNES_RUNNER_API_SAMPLE_REPLACEMENT_SIZE ||
      (api->capabilities & SR_RUNNER_CAP_AUDIO_SAMPLE_REPLACEMENT) == 0u ||
      !api->configure_sample_replacements)
    return false;
  return api->configure_sample_replacements(runner, &set) == SR_RESULT_OK;
}

void InstrumentReplacements_BindRunner(SrRunnerHandle *runner) {
  if (runner == NULL && s_pushed_enabled && Push(false))
    s_pushed_enabled = false;
  s_runner = runner;
  if (runner != NULL) {
    s_dirty = true;
    InstrumentReplacements_FrameTick();
  }
}

int InstrumentReplacements_LoadWithOverlay(const char *manifest_path,
                                           const char *overlay_path) {
  /* The chip must stop reading the old frames before they are freed. */
  if (s_pushed_enabled && Push(false)) s_pushed_enabled = false;
  FreeStaged();
  s_log = getenv("AR_INSTRUMENTLOG") != NULL;
  /* One instrument pack is active at a time, so order only matters between
   * the pack and a hand-authored manifest: the pack wins a shared identity. */
  if (overlay_path) ReadManifest(overlay_path);
  if (manifest_path) ReadManifest(manifest_path);
  if (s_entry_count)
    RuntimeLog_Printf("[instrument-manifest] %d replacement(s) from %d "
                      "file(s)\n", s_entry_count, s_frame_buffer_count);
  s_dirty = true;
  return s_entry_count;
}

void InstrumentReplacements_ApplySetting(void) {
  s_dirty = true;
  InstrumentReplacements_FrameTick();
}

void InstrumentReplacements_FrameTick(void) {
  const bool enabled = g_settings.music_replacements && s_entry_count > 0;
  if (!s_dirty) return;
  if (!enabled && !s_pushed_enabled) {
    s_dirty = false;
    return;
  }
  if (Push(enabled)) {
    s_pushed_enabled = enabled;
    s_dirty = false;
  }
}

void InstrumentReplacements_Shutdown(void) {
  if (s_pushed_enabled && Push(false)) s_pushed_enabled = false;
  FreeStaged();
  s_dirty = false;
}

const SrSampleReplacement *InstrumentReplacements_Entries(int *count) {
  if (count) *count = s_entry_count;
  return s_entries;
}
