/* Synthetic emitted-stub and real SDK upload transaction contract. */
#include "snesrecomp/game/bootstrap.h"
#include "snesrecomp/game/runtime.h"
#include "snesrecomp/game/cpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "generated.c"

enum {
  kRomBytes = 0x10000, kUploadSource = 0xc00100, kUploadDestination = 0x0200,
  kShortEntry = 0x029a56, kLongEntry = 0x029964, kStack = 0x01ed,
  kLegacyPopBytes = 4, kInvalidMode = 2,
  kHeaderTitle = 0xffc0, kHeaderMapMode = 0xffd5, kHeaderSize = 0xffd7,
  kHeaderChecksumInverse = 0xffdc, kHeaderResetHigh = 0xfffd,
  kHiRomMapping = 0x21, kRomSizeExponent = 6, kResetHigh = 0x80,
  kUploadScriptOffset = 0x100, kPayloadByte = 0x5a,
};
static unsigned s_source_calls, s_custom_calls, s_commit_calls, s_legacy_pops;
static unsigned s_failure, s_step;
static RecompCompiledEntry s_expected;
static void Check(bool value, const char *message) {
  if (value) return;
  fprintf(stderr, "SPC source contract failed: %s\n", message);
  exit(1);
}
void RtlApuLock(void) {}
void RtlApuUnlock(void) {}
static void Frame(void) {}
const DispatchEntry g_dispatch_table[] = {
  {kShortEntry, {ShortUpload_M0X0, ShortUpload_M0X1, ShortUpload_M1X0, ShortUpload_M1X1}},
  {kLongEntry, {LongUpload_M0X0, LongUpload_M0X1, LongUpload_M1X0, LongUpload_M1X1}},
};
const unsigned g_dispatch_table_count = sizeof(g_dispatch_table) / sizeof(*g_dispatch_table);

static bool Source(CpuState *cpu, uint32_t *source24) {
  (void)cpu;
  ++s_source_calls;
  Check(s_step++ == 0, "source order");
  /* A nested diagnostic observer must not change this upload's provenance. */
  g_last_recomp_func = "unrelated diagnostic alias 9A56 9964";
  *source24 = kUploadSource;
  return s_failure != 1;
}
static bool Customize(CpuState *cpu, const SrSpcUploadContext *upload, uint32_t source24) {
  (void)cpu;
  ++s_custom_calls;
  Check(s_step++ == 1, "customization order");
  if (s_expected.entry_pc24 == 0) {
    Check(upload->struct_size == SR_SPC_UPLOAD_CONTEXT_V2_SIZE, "legacy context extent");
  } else {
    Check(upload->struct_size >= SR_SPC_UPLOAD_CONTEXT_V3_SIZE, "new context extent");
    Check(upload->compiled_entry.entry_pc24 == s_expected.entry_pc24 &&
        upload->compiled_entry.compiled_m == s_expected.compiled_m &&
        upload->compiled_entry.compiled_x == s_expected.compiled_x, "immutable compiled facts");
  }
  Check(source24 == kUploadSource && upload->block_count == 1 &&
      upload->entry_point == kUploadDestination &&
      upload->apu_ram[kUploadDestination] == kPayloadByte, "actual IPL copy before customization");
  return s_failure != 2;
}
static void Commit(SrSpcUploadContext *upload) {
  (void)upload;
  ++s_commit_calls;
  Check(s_step++ == 2, "commit order");
}
static int LegacyPop(const CpuState *cpu) {
  (void)cpu;
  ++s_legacy_pops;
  return kLegacyPopBytes;
}
static void ResetObservation(void) {
  s_source_calls = s_custom_calls = s_commit_calls = s_legacy_pops = s_step = 0;
}
static void CheckObservation(void) {
  Check(s_source_calls == 1 && s_custom_calls == (s_failure != 1) &&
      s_commit_calls == (s_failure == 0), "failure preserves earlier effects");
}
static void BuildRom(uint8_t *rom) {
  memset(rom, 0, kRomBytes);
  memcpy(rom + kHeaderTitle, "SPC SOURCE CONTRACT  ", 21);
  rom[kHeaderMapMode] = kHiRomMapping;
  rom[kHeaderSize] = kRomSizeExponent;
  rom[kHeaderChecksumInverse] = rom[kHeaderChecksumInverse + 1] = 0xff;
  rom[kHeaderResetHigh] = kResetHigh;
  static const uint8_t image[] = {1, 0, 0, 2, kPayloadByte, 0, 0, 0, 2};
  memcpy(rom + kUploadScriptOffset, image, sizeof(image));
}
int main(void) {
  static const RtlGameIdentity identity = {
    .struct_size = RTL_GAME_IDENTITY_V1_SIZE, .game_id = "spc-source",
    .display_name = "SPC source contract", .save_name_prefix = "spc-source",
  };
  static const RtlGameExecutionApi execution = {
    .struct_size = RTL_GAME_EXECUTION_API_V2_SIZE, .run_frame = Frame,
  };
  static const RtlGameAudioApi audio = {
    .struct_size = RTL_GAME_AUDIO_API_V2_SIZE, .capabilities = RTL_GAME_AUDIO_CAP_SPC_UPLOAD,
    .spc_upload_source = Source, .spc_upload_customize = Customize,
    .spc_upload_commit = Commit, .spc_upload_stack_pop = LegacyPop,
  };
  static const RtlGameModule module = {
    .abi_version = RTL_GAME_MODULE_ABI_VERSION, .struct_size = RTL_GAME_MODULE_V2_SIZE,
    .capabilities = RTL_GAME_MODULE_CAP_IDENTITY | RTL_GAME_MODULE_CAP_EXECUTION |
        RTL_GAME_MODULE_CAP_AUDIO,
    .identity = &identity, .execution = &execution, .audio = &audio,
  };
  uint8_t *rom = malloc(kRomBytes);
  Check(rom != NULL, "ROM allocation");
  BuildRom(rom);
  Check(RtlRegisterGame(&module) == SR_RESULT_OK, "legacy audio API registration");
  Check(SnesInit(rom, kRomBytes) != NULL, "synthetic ROM startup");
  for (unsigned kind = 0; kind < 2; ++kind) {
    for (unsigned mx = 0; mx < 4; ++mx) {
      for (s_failure = 0; s_failure < 3; ++s_failure) {
        CpuState cpu;
        memset(&cpu, 0, sizeof(cpu));
        cpu_state_init(&cpu, g_ram);
        cpu.S = kStack;
        cpu.m_flag = !(mx >> 1);
        cpu.x_flag = !(mx & 1);
        cpu.PB = 0x55;
        s_expected = (RecompCompiledEntry){kind ? kLongEntry : kShortEntry, mx >> 1, mx & 1};
        ResetObservation();
        Check(g_dispatch_table[kind].variant[mx](&cpu) == RECOMP_RETURN_NORMAL, "stub result");
        Check(cpu.S == kStack + (kind ? RTL_SPC_UPLOAD_RETURN_LONG : RTL_SPC_UPLOAD_RETURN_SHORT),
            "explicit return bytes apply even after upload failure");
        Check(cpu.m_flag == !(mx >> 1) && cpu.x_flag == !(mx & 1) && cpu.PB == 0x55,
            "compiled source is independent of live CPU state");
        Check(!g_recomp_stack_top && !s_legacy_pops, "stub scope and explicit return ownership");
        CheckObservation();
      }
    }
  }
  for (s_failure = 0; s_failure < 3; ++s_failure) {
    CpuState cpu = {0};
    cpu.S = kStack;
    s_expected = (RecompCompiledEntry){0};
    ResetObservation();
    Check(RtlUploadSpcImageFromDp(&cpu) == (s_failure == 0), "legacy upload result");
    Check(cpu.S == kStack + kLegacyPopBytes && s_legacy_pops == 1, "legacy return callback");
    CheckObservation();
  }
  static const struct {
    RecompCompiledEntry source;
    unsigned return_bytes;
  } invalid_calls[] = {
    {{0, 0, 0}, RTL_SPC_UPLOAD_RETURN_LONG},
    {{0x1000000u | kLongEntry, 0, 0}, RTL_SPC_UPLOAD_RETURN_LONG},
    {{kLongEntry, kInvalidMode, 0}, RTL_SPC_UPLOAD_RETURN_LONG},
    {{kLongEntry, 0, kInvalidMode}, RTL_SPC_UPLOAD_RETURN_LONG},
    {{kLongEntry, 0, 0}, 0},
    {{kLongEntry, 0, 0}, 1},
    {{kLongEntry, 0, 0}, 4},
  };
  for (unsigned i = 0; i < sizeof(invalid_calls) / sizeof(*invalid_calls); ++i) {
    CpuState cpu = {0}, before;
    cpu.S = kStack;
    memcpy(&before, &cpu, sizeof(cpu));
    ResetObservation();
    Check(!RtlUploadSpcImageFromEntry(&cpu, invalid_calls[i].source,
        invalid_calls[i].return_bytes), "malformed invocation rejected");
    Check(!memcmp(&cpu, &before, sizeof(cpu)) && !s_source_calls && !s_legacy_pops,
        "malformed invocation has no CPU, upload or return effect");
  }
  SnesShutdown();
  free(rom);
  puts("SPC source: 24 compiled transactions, 3 legacy calls and 7 malformed calls passed");
  return 0;
}
