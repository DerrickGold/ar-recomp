#include "snesrecomp/game/bootstrap.h"
#include "snesrecomp/game/generated_support.h"
#include "snesrecomp/game/cpu.h"
#include "snesrecomp/game/trace.h"
#include "runner_internal.h"
#include "runner_game_module_internal.h"
#include "runner_state_internal.h"
#include "paired_tail_internal.h"
#include "snes/apu.h"
#include "snes/cart.h"
#include "snes/cpu.h"
#include "snes/dma.h"
#include "snes/dsp.h"
#include "snes/ppu.h"
#include "snes/saveload.h"
#include "snes/snes.h"
#include "snes/spc.h"

#include <stdio.h>
#include <string.h>

uint8 g_ram[kSnesWramSize];
uint8 *g_sram;
int g_sram_size;
const uint8 *g_rom;
Ppu *g_ppu;
Dma *g_dma;
int snes_frame_counter;
SnesRdnmiReadHook *g_snes_rdnmi_read_hook;
SrEventMask g_sr_runner_event_mask;
void (*g_apu_spc_dsp_write_hook)(Apu *, uint8_t, uint8_t);
bool (*g_apu_spc_dsp_write_filter_hook)(Apu *, uint8_t, uint8_t *);
void (*g_apu_extra_saveload_hook)(Apu *, SaveLoadInfo *);
void (*g_spc_opcode_patch_hook)(Spc *, uint16_t);
int (*g_spc_opcode_cycle_hook)(Spc *, uint16_t, int);

void sr_runner_emit_event(Snes *snes, SrEventMask event_mask,
                          SrRunnerEvent *event) {
    (void)snes;
    (void)event_mask;
    (void)event;
}

void sr_runner_emit_interrupt(Snes *snes, SrInterruptKind kind,
                              uint32_t flags, uint32_t pc24,
                              uint16_t vector, int32_t scanline,
                              const char *label) {
    (void)snes;
    (void)kind;
    (void)flags;
    (void)pc24;
    (void)vector;
    (void)scanline;
    (void)label;
}

void sr_runner_clear_event_subscriptions(Snes *snes) { (void)snes; }
void sr_runner_clear_audio_trace_subscriptions(Snes *snes) { (void)snes; }

static Snes test_snes;
static Cpu test_cpu;
static Apu test_apu;
static Dsp test_dsp;
static Spc test_spc;
static Cart test_cart;
static Dma test_dma;
static Ppu test_ppu;
static uint8 test_rom[0x10000];
static int initialize_count;
static int reset_count;
static int ppu_reset_count;
static int dma_reset_count;
static int msu_init_count;
static int free_count;
static int abi_bind_count;
static int abi_unbind_count;
static SrRunnerHandle *abi_bound_runner;
static int cpu_provider_bind_count;
static int cpu_provider_unbind_count;
static int execution_provider_bind_count;
static int execution_provider_unbind_count;
static int ppu_service_bind_count;
static int ppu_service_unbind_count;
static int ppu_frame_policy_count;
static int trace_bind_count;
static int trace_unbind_count;
static int edge_digest_bind_count;
static int edge_digest_unbind_count;
static int draw_frame_count;
static int initialization_context_valid = 1;
static bool initialize_success = true;
static bool load_rom_success = true;
static int failures;
static int dsp_routing_count;
static int state_routing_count;
static int extension_dsp_count;
static int extension_opcode_count;
static int extension_save_count;
static int extension_upload_count;
static int rdnmi_context_valid;
static int apu_lock_count;
static int apu_unlock_count;
static bool extended_voices_enabled;
static int virtual_register_voice = -1;
static uint8 virtual_register_address;
static uint8 virtual_register_value;
static size_t extension_saved_bytes;

SrResult sr_runner_apply_ppu_frame_policy(
        Snes *snes, const SrPpuFramePolicy *policy) {
    if (snes != &test_snes || policy == NULL ||
        policy->struct_size < SR_PPU_FRAME_POLICY_V2_SIZE)
        return SR_RESULT_INVALID_ARGUMENT;
    ++ppu_frame_policy_count;
    return SR_RESULT_OK;
}

SrRunnerHandle *sr_runner_handle(Snes *snes) {
    return (SrRunnerHandle *)(void *)snes;
}

void sr_runner_set_cpu_state_provider(
        Snes *snes, RtlGameCpuStateQueryFunc *provider, void *user_data,
        const void *component_handle) {
    (void)snes;
    if (provider != NULL && user_data == &test_cpu &&
        component_handle == &test_cpu) {
        ++cpu_provider_bind_count;
    } else if (provider == NULL && user_data == NULL &&
               component_handle == NULL) {
        ++cpu_provider_unbind_count;
    }
}

void sr_runner_set_execution_state_provider(
        Snes *snes, RtlGameExecutionStateQueryFunc *provider,
        void *user_data) {
    (void)snes;
    if (provider != NULL && user_data == &test_cpu) {
        ++execution_provider_bind_count;
    } else if (provider == NULL && user_data == NULL) {
        ++execution_provider_unbind_count;
    }
}

void sr_runner_bind_ppu_services(Snes *snes, bool enabled) {
    (void)snes;
    if (enabled) ++ppu_service_bind_count;
    else ++ppu_service_unbind_count;
}

void sr_trace_bind_runner(Snes *snes, int enabled) {
    (void)snes;
    if (enabled) ++trace_bind_count;
    else ++trace_unbind_count;
}

void sr_edge_digest_bind_runner(Snes *snes, int enabled) {
    (void)snes;
    if (enabled) ++edge_digest_bind_count;
    else ++edge_digest_unbind_count;
}

static void check(int condition, const char *message) {
    if (condition) return;
    ++failures;
    fprintf(stderr, "runtime CPU infra failed: %s\n", message);
}

/* Real call/return helpers use a bank-zero memory model. The fixture owns
 * observation only; production scope/arbitration and frame reads stay linked. */
static bool physical_active, physical_recording;
static unsigned physical_reads, physical_writes, physical_sequence;
static unsigned physical_end_order, physical_leave_order;
static uint16 physical_read_address[3];
static uint8 physical_read_value[3];
int g_sr_exit_mx_check_enabled;
int g_sr_exit_stack_check_enabled;
int g_sr_call_mx_check_enabled;

/* This isolated contract test has no diagnostic or trace backend. */
int g_sr_entry_mx_check_enabled;
int g_sr_mx_history_enabled;
const char *g_sr_trap_function;
void cpu_dbg_funcname(const char *name) { (void)name; }
/* sr_call_site reports a width with no compiled body; no case here has one. */
RecompReturn sr_missing_mx_variant_warn(CpuState *cpu, uint32 target_pc24,
                                        uint8 requested_m, uint8 requested_x,
                                        const char *function_name) {
    (void)cpu; (void)target_pc24; (void)requested_m; (void)requested_x;
    (void)function_name;
    return RECOMP_RETURN_NORMAL;
}
void sr_entry_mx_fail(CpuState *cpu, int expected_m, int expected_x,
                      const char *name, uint32 pc24) {
    (void)cpu; (void)expected_m; (void)expected_x; (void)name; (void)pc24;
    abort();
}
void sr_mx_history_record(uint32 pc24, int m, int x) {
    (void)pc24; (void)m; (void)x;
}
void sr_entry_trap_function(CpuState *cpu, const char *name, uint32 pc24) {
    (void)cpu; (void)name; (void)pc24;
}

uint8 cpu_read8(CpuState *cpu, uint8 bank, uint16 address) {
    (void)cpu;
    check(bank == 0, "PF_MEMORY_BANK: physical frame reads bank zero");
    if (physical_recording) {
        check(physical_reads < 3u, "PF_READ_COUNT: bounded physical frame");
        if (physical_reads < 3u) {
            physical_read_address[physical_reads] = address;
            physical_read_value[physical_reads] = g_ram[address];
        }
        ++physical_reads;
        ++physical_sequence;
    }
    return g_ram[address];
}
void cpu_write8(CpuState *cpu, uint8 bank, uint16 address, uint8 value) {
    (void)cpu;
    check(bank == 0, "PF_MEMORY_BANK: physical frame writes bank zero");
    g_ram[address] = value;
    if (physical_recording) ++physical_writes;
}
void sr_exit_mx_fail(CpuState *cpu, int m, int x, const char *name, uint32 pc) {
    (void)cpu; (void)m; (void)x; (void)name; (void)pc;
    check(0, "PF_UNEXPECTED_EXIT_MX");
}
void sr_exit_s_fail(CpuState *cpu, uint32 entry, uint32 stack,
                    const char *name, uint32 pc) {
    (void)cpu; (void)entry; (void)stack; (void)name; (void)pc;
    check(0, "PF_UNEXPECTED_EXIT_S");
}
void sr_call_mx_fail(CpuState *cpu, int m, int x, const char *name, uint32 pc) {
    (void)cpu; (void)m; (void)x; (void)name; (void)pc;
    check(0, "PF_UNEXPECTED_CALL_MX");
}
int cpu_dispatch_has_entry(CpuState *cpu, uint32 pc) {
    (void)cpu; (void)pc;
    return 0;
}
static SrNativeContinuationLeaf test_indirect_leaf;

SrNativeContinuationLeaf sr_lookup_indirect_dispatch(CpuState *cpu, uint32 pc) {
    (void)cpu; (void)pc;
    return test_indirect_leaf;
}

void cpu_trace_trapped_dispatch(CpuState *cpu, uint32 pc, uint32 source) {
    (void)cpu; (void)pc; (void)source;
}

RecompReturn sr_unresolved_indirect_jump(CpuState *cpu, uint32 pc) {
    (void)cpu; (void)pc;
    return RECOMP_RETURN_NORMAL;
}

void cpu_trace_resolved_dispatch(CpuState *cpu, uint32 pc, uint32 source) {
    (void)cpu; (void)pc; (void)source;
}

Snes *snes_init(uint8 *ram) {
    memset(&test_snes, 0, sizeof(test_snes));
    memset(&test_cpu, 0, sizeof(test_cpu));
    memset(&test_cart, 0, sizeof(test_cart));
    memset(&test_dma, 0, sizeof(test_dma));
    memset(&test_apu, 0, sizeof(test_apu));
    memset(&test_dsp, 0, sizeof(test_dsp));
    memset(&test_spc, 0, sizeof(test_spc));
    test_snes.ram = ram;
    test_snes.cpu = &test_cpu;
    test_snes.cart = &test_cart;
    test_snes.dma = &test_dma;
    test_snes.ppu = &test_ppu;
    test_snes.apu = &test_apu;
    test_apu.dsp = &test_dsp;
    test_apu.spc = &test_spc;
    test_spc.apu = &test_apu;
    test_cart.snes = &test_snes;
    test_dma.snes = &test_snes;
    return &test_snes;
}

bool snes_loadRom(Snes *snes, const uint8 *data, int length) {
    if (!load_rom_success) return false;
    snes->cart->rom = (uint8 *)data;
    snes->cart->romSize = (uint32)length;
    snes->cart->ram = g_ram + 0x18000;
    snes->cart->ramSize = 0x2000u;
    return length > 0;
}

void snes_free(Snes *snes) {
    if (snes != NULL) ++free_count;
}

void snes_reset(Snes *snes, bool hard) {
    (void)snes; (void)hard; ++reset_count;
}
void snes_beginVblank(Snes *snes) {
    if (snes == NULL) return;
    snes->hPos = 0u;
    snes->vPos = 225u;
    snes->inVblank = true;
}
uint32_t sr_runner_transition_game_timing(
        Snes *snes, SrGameTimingOperation operation, uint32_t flags) {
    bool enter_nmi;
    if (snes == NULL) return 0u;
    if (operation == SR_GAME_TIMING_BEGIN_FRAME_SLICE) {
        snes_beginVblank(snes);
        snes->forceNmi = true;
        snes->nmiAvail = true;
        return 0u;
    }
    enter_nmi =
        (flags & SR_GAME_TIMING_DISPATCH_NMI_IF_ENABLED) != 0u &&
        snes->nmiEnabled;
    snes->forceNmi = false;
    snes->inNmi = snes->inNmi || enter_nmi;
    return enter_nmi ? SR_GAME_TIMING_TRANSITION_NMI_ENTERED : 0u;
}
void ppu_reset(Ppu *ppu) { (void)ppu; ++ppu_reset_count; }
void dma_reset(Dma *dma) { (void)dma; ++dma_reset_count; }
void msu1_init(void) { ++msu_init_count; }
bool dsp_extendedVoicesEnabled(void) { return extended_voices_enabled; }
void dsp_setExtendedVoicesEnabled(bool enabled) {
    extended_voices_enabled = enabled;
}
void dsp_setVoiceBus(Dsp *dsp, int channel, DspVoiceBus bus) {
    if (dsp != NULL && channel >= 0 && channel < kDspMaximumVoiceCount)
        dsp->voiceBus[channel] = (uint8_t)bus;
}
void dsp_writeVirtualVoiceRegister(Dsp *dsp, int channel,
                                   uint8_t source_address, uint8_t value) {
    (void)dsp;
    virtual_register_voice = channel;
    virtual_register_address = source_address;
    virtual_register_value = value;
}
void dsp_writeVirtualVoiceControl(Dsp *dsp, int channel,
                                  uint8_t global_address, bool enabled) {
    (void)dsp; (void)channel; (void)global_address; (void)enabled;
}
void dsp_writeHardwareVoiceMask(Dsp *dsp, uint8_t address, uint8_t value,
                                uint8_t update_mask) {
    (void)dsp; (void)address; (void)value; (void)update_mask;
}
unsigned rtl_poll_apu_port_zero(unsigned port, uint8_t *status) {
    (void)port;
    (void)status;
    return 0u;
}
void RtlApuLock(void) { ++apu_lock_count; }
void RtlApuUnlock(void) { ++apu_unlock_count; }
int RtlCaptureApuAudit(const char *prefix) {
    (void)prefix;
    return 1;
}
void audio_trace_reset(void) {}

uint8 *RomPtr(uint32 address) {
    return &test_rom[address & (sizeof(test_rom) - 1u)];
}

static bool initialize_game(const RtlGameInitializeContext *context) {
    ++initialize_count;
    initialization_context_valid &= context != NULL &&
        context->struct_size == RTL_GAME_INITIALIZE_CONTEXT_V1_SIZE &&
        context->runner == (SrRunnerHandle *)(void *)&test_snes;
    if (context != NULL &&
        (context->flags & RTL_GAME_INITIALIZE_HAS_ROM) != 0u) {
        initialization_context_valid &=
            context->flags == RTL_GAME_INITIALIZE_HAS_ROM &&
            context->rom_data == test_rom &&
            context->rom_byte_size == sizeof(test_rom);
    } else if (context != NULL) {
        initialization_context_valid &= context->flags == 0u &&
            context->rom_data == NULL && context->rom_byte_size == 0u;
    }
    return initialize_success;
}

static void run_frame(void) {}
static void draw_ppu_frame(void) { ++draw_frame_count; }

static SrResult query_cpu_state(
        void *user_data, SrCpuStateSnapshot *out_state) {
    if (user_data != &test_cpu || out_state == NULL)
        return SR_RESULT_INVALID_ARGUMENT;
    return SR_RESULT_OK;
}

static SrResult query_execution_state(
        void *user_data, SrExecutionSnapshot *out_state) {
    if (user_data != &test_cpu || out_state == NULL)
        return SR_RESULT_INVALID_ARGUMENT;
    return SR_RESULT_OK;
}

static int read_rdnmi(const RtlRdnmiReadContext *context) {
    rdnmi_context_valid = context != NULL &&
        context->struct_size == RTL_RDNMI_READ_CONTEXT_V2_SIZE &&
        context->flags == (RTL_RDNMI_FORCE_NMI | RTL_RDNMI_AVAILABLE);
    return 1;
}
static void runner_changed(SrRunnerHandle *runner) {
    if (runner != NULL) {
        ++abi_bind_count;
        abi_bound_runner = runner;
    } else {
        ++abi_unbind_count;
        abi_bound_runner = NULL;
    }
}

static void route_dsp_write(const RtlAudioDspWriteContext *context,
                            RtlAudioDspWriteRouting *routing) {
    check(context != NULL &&
              context->struct_size >= RTL_AUDIO_DSP_WRITE_CONTEXT_V2_SIZE &&
              context->apu_ram == test_apu.ram &&
              context->voice_bus == test_dsp.voiceBus &&
              context->spc_x == 0x12u && context->dsp_address == 0x74u &&
              context->dsp_value == 0x09u,
          "DSP routing context");
    ++dsp_routing_count;
    routing->update_count = 1u;
    routing->update[0].voice = 7u;
    routing->update[0].bus = RTL_AUDIO_VOICE_BUS_SFX;
}

static void route_state_loaded(const RtlAudioStateLoadedContext *context,
                               RtlAudioStateLoadedRouting *routing) {
    check(context != NULL &&
              context->struct_size >=
                  RTL_AUDIO_STATE_LOADED_CONTEXT_V2_SIZE &&
              context->apu_ram == test_apu.ram &&
              context->voice_bus_count == 40u,
          "state-loaded routing context");
    ++state_routing_count;
    routing->voice_bus_count = context->voice_bus_count;
    memset(routing->voice_bus, RTL_AUDIO_VOICE_BUS_MUSIC,
           routing->voice_bus_count);
    routing->voice_bus[6] = RTL_AUDIO_VOICE_BUS_SFX;
}

static bool route_extension_dsp_write(
        RtlAudioExtensionContext *context, uint8_t address, uint8_t *value) {
    check(context != NULL &&
              context->struct_size >= RTL_AUDIO_EXTENSION_CONTEXT_V2_SIZE &&
              context->apu_ram == test_apu.ram &&
              context->apu_ram_byte_size == sizeof(test_apu.ram) &&
              context->hardware_voice_count == 8u &&
              context->extended_voice_count == 32u &&
              context->spc_x == 0x12u && address == 0x74u &&
              value != NULL && *value == 0x09u &&
              context->dsp_operation != NULL,
          "audio-extension DSP context");
    ++extension_dsp_count;
    check(context->dsp_operation(
              context->service_context,
              RTL_AUDIO_DSP_WRITE_VIRTUAL_REGISTER,
              8u, address, *value, 0u),
          "audio-extension DSP operation");
    return false;
}

static void route_extension_spc_opcode(
        RtlAudioExtensionContext *context, uint16_t opcode_pc) {
    check(context != NULL && opcode_pc == 0x1234u &&
              context->spc_pc == 0x1234u && context->spc_x == 0x12u,
          "audio-extension SPC context");
    ++extension_opcode_count;
    context->spc_pc = 0x4567u;
    context->spc_x = 0x34u;
    context->spc_z = 1u;
}

static unsigned extension_filter_count;
static bool filter_extension_spc_opcode(uint16_t pc) {
    ++extension_filter_count;
    return pc == 0x1234u;
}

static int route_extension_spc_cycle(uint16_t opcode_pc, int cycles) {
    check(opcode_pc == 0x1234u && cycles == 5,
          "audio-extension cycle context");
    return 0;
}

static void route_extension_save(RtlAudioSaveContext *context) {
    uint32_t marker = 0x12345678u;
    check(context != NULL &&
              context->struct_size >= RTL_AUDIO_SAVE_CONTEXT_V2_SIZE &&
              context->transfer != NULL,
          "audio-extension save context");
    ++extension_save_count;
    (void)context->transfer(
        context->service_context, RTL_AUDIO_SAVE_U32, &marker, 1u);
}

static void transfer_extension_state(
        SaveLoadInfo *info, void *data, size_t data_size) {
    (void)info;
    (void)data;
    extension_saved_bytes += data_size;
}

static void route_extension_upload(
        RtlAudioExtensionContext *context, uint32_t source24) {
    check(context != NULL && context->apu_ram == test_apu.ram &&
              source24 == 0x1a94b8u,
          "audio-extension upload context");
    ++extension_upload_count;
}

static bool test_spc_upload_source(CpuState *cpu, uint32_t *source24) {
    (void)cpu;
    if (source24 == NULL) return false;
    *source24 = 0x008000u;
    return true;
}

static bool test_spc_upload_prepare_raw(
        CpuState *cpu, SrSpcUploadContext *upload, uint32_t source24) {
    (void)cpu;
    return upload != NULL && source24 == 0x008000u;
}

static bool test_handshaked_port(uint8_t port, uint8_t value) {
    (void)port;
    (void)value;
    return true;
}

static void test_registration_and_initialization(void) {
    static const RtlGameIdentity identity = {
        .struct_size = RTL_GAME_IDENTITY_V1_SIZE,
        .game_id = "test",
        .display_name = "Runner Contract Test",
        .save_name_prefix = "test",
    };
    static const RtlGameLifecycleApi lifecycle = {
        .struct_size = RTL_GAME_LIFECYCLE_API_V1_SIZE,
        .initialize = initialize_game,
        .runner_changed = runner_changed,
    };
    static const RtlGameExecutionApi execution = {
        .struct_size = RTL_GAME_EXECUTION_API_V2_SIZE,
        .run_frame = run_frame,
        .draw_ppu_frame = draw_ppu_frame,
        .read_rdnmi = read_rdnmi,
    };
    static const RtlGameStateProviderApi state_providers = {
        .struct_size = RTL_GAME_STATE_PROVIDER_API_V1_SIZE,
        .user_data = &test_cpu,
        .cpu_component_handle = &test_cpu,
        .query_cpu_state = query_cpu_state,
        .query_execution_state = query_execution_state,
    };
    static const RtlGameAudioApi audio = {
        .struct_size = RTL_GAME_AUDIO_API_V3_SIZE,
        .capabilities = RTL_GAME_AUDIO_CAP_SPC_UPLOAD |
                        RTL_GAME_AUDIO_CAP_VOICE_ROUTING |
                        RTL_GAME_AUDIO_CAP_EXTENSION,
        .spc_upload_source = test_spc_upload_source,
        .dsp_write_routing = route_dsp_write,
        .state_loaded_routing = route_state_loaded,
        .extension_dsp_write = route_extension_dsp_write,
        .extension_spc_opcode = route_extension_spc_opcode,
        .extension_spc_cycle = route_extension_spc_cycle,
        .extension_save = route_extension_save,
        .extension_upload = route_extension_upload,
        .spc_upload_prepare_raw = test_spc_upload_prepare_raw,
        /* Deliberately outside V3's readable extent. */
        .extension_spc_opcode_filter = filter_extension_spc_opcode,
    };
    static const RtlGameModule module = {
        .abi_version = RTL_GAME_MODULE_ABI_VERSION,
        .struct_size = RTL_GAME_MODULE_V2_SIZE,
        .capabilities = RTL_GAME_MODULE_CAP_IDENTITY |
                        RTL_GAME_MODULE_CAP_LIFECYCLE |
                        RTL_GAME_MODULE_CAP_EXECUTION |
                        RTL_GAME_MODULE_CAP_STATE_PROVIDERS |
                        RTL_GAME_MODULE_CAP_AUDIO,
        .identity = &identity,
        .lifecycle = &lifecycle,
        .execution = &execution,
        .state_providers = &state_providers,
        .audio = &audio,
    };
    RtlGameModule incompatible = module;
    RtlGameModule malformed = module;
    RtlGameExecutionApi missing_frame = execution;
    incompatible.abi_version = RTL_GAME_MODULE_ABI_VERSION + 1u;
    check(RtlRegisterGame(NULL) == SR_RESULT_INVALID_ARGUMENT,
          "null game module rejected");
    check(RtlRegisterGame(&incompatible) == SR_RESULT_UNSUPPORTED,
          "incompatible game module rejected");
    incompatible = module;
    incompatible.capabilities |= UINT64_C(0x8000000000000000);
    check(RtlRegisterGame(&incompatible) == SR_RESULT_UNSUPPORTED,
          "unknown game capability rejected");
    malformed.capabilities &= ~RTL_GAME_MODULE_CAP_AUDIO;
    check(RtlRegisterGame(&malformed) == SR_RESULT_INVALID_ARGUMENT,
          "module capability and table mismatch rejected");
    malformed = module;
    missing_frame.run_frame = NULL;
    malformed.execution = &missing_frame;
    check(RtlRegisterGame(&malformed) == SR_RESULT_INVALID_ARGUMENT,
          "missing required frame callback rejected");
    RtlAudioExtensionConfigure(true);
    check(RtlRegisterGame(&module) == SR_RESULT_OK,
          "game module registration");
    check(strcmp(RtlGameIdentifier(), "test") == 0,
          "registered game identity");
    check(RtlGameDrawPpuFrame() && draw_frame_count == 1,
          "registered draw callback");
    check(g_snes_rdnmi_read_hook == read_rdnmi,
          "direct RDNMI hook registration");
    {
        const RtlRdnmiReadContext context = {
            RTL_RDNMI_READ_CONTEXT_V2_SIZE,
            RTL_RDNMI_FORCE_NMI | RTL_RDNMI_AVAILABLE,
            RTL_RDNMI_UNKNOWN_READ_SITE,
        };
        check(g_snes_rdnmi_read_hook(&context) == 1 && rdnmi_context_valid,
              "RDNMI fixed-width callback context");
    }
    check(g_apu_spc_dsp_write_hook != NULL,
          "DSP routing hook registration");
    check(extended_voices_enabled &&
              g_apu_spc_dsp_write_filter_hook != NULL &&
              g_spc_opcode_patch_hook != NULL &&
              g_spc_opcode_cycle_hook != NULL &&
              g_apu_extra_saveload_hook != NULL,
          "audio-extension hook registration");
    check(msu_init_count == 1, "MSU initialization");

    check(SnesInit(test_rom, (int)sizeof(test_rom)) == &test_snes,
          "ROM-backed initialization");
    check(initialize_count == 1 && initialization_context_valid,
          "game initialization callback context");
    check(RtlRegisterGame(&module) == SR_RESULT_BUSY,
          "registration rejected while a runner is active");
    check(abi_bind_count == 1 && abi_unbind_count == 0 &&
              abi_bound_runner == (SrRunnerHandle *)(void *)&test_snes,
          "runner ABI initial bind");
    check(cpu_provider_bind_count == 1 &&
              execution_provider_bind_count == 1 &&
              ppu_service_bind_count == 1 && trace_bind_count == 1 &&
              edge_digest_bind_count == 1,
          "runner-owned service publication");
    check(reset_count == 1, "hard reset after ROM load");
    check(g_snes_cpu == &test_cpu && g_ppu == &test_ppu && g_dma == &test_dma,
          "device publication");
    check(g_rom == test_rom && g_sram == g_ram + 0x18000 &&
          g_sram_size == 0x2000, "cartridge memory publication");
    check(!test_cpu.e && test_cpu.sp == 0x01ffu && !test_cpu.mf &&
          !test_cpu.xf && test_cpu.i, "native-mode bootstrap");

    check(RtlGameFrameBegin() == 0 && test_snes.forceNmi &&
              test_snes.nmiAvail && test_snes.vPos == 225u &&
              test_snes.inVblank,
          "direct game-frame begin adapter");
    check(RtlGameFrameComplete(UINT32_C(0x80000000)) == -1 &&
              test_snes.forceNmi,
          "invalid game-frame completion preserves timing state");
    test_snes.inNmi = true;
    test_snes.nmiEnabled = false;
    check(RtlGameFrameComplete(
              RTL_GAME_FRAME_DISPATCH_NMI_IF_ENABLED) == 0 &&
              !test_snes.forceNmi && test_snes.inNmi,
          "disabled NMI gate reports no new transition");
    test_snes.nmiEnabled = true;
    check(RtlGameFrameComplete(
              RTL_GAME_FRAME_DISPATCH_NMI_IF_ENABLED) ==
                  RTL_GAME_FRAME_NMI_ENTERED &&
              test_snes.inNmi,
          "enabled NMI gate reports transition");
    test_snes.inNmi = false;
    test_snes.nmiEnabled = false;

    test_ppu.inidisp = 0x8fu;
    test_ppu.bgmode = 0x17u;
    test_ppu.screenEnabled[0] = 0x15u;
    test_ppu.screenEnabled[1] = 0x0au;
    {
        const uint32_t display = RtlGamePpuDisplayState();
        check(RTL_GAME_PPU_DISPLAY_CONTROL(display) == 0x8fu &&
                  RTL_GAME_PPU_BG_MODE_CONTROL(display) == 0x17u &&
                  RTL_GAME_PPU_MAIN_SCREEN(display) == 0x15u &&
                  RTL_GAME_PPU_SUB_SCREEN(display) == 0x0au,
              "direct PPU display-state adapter");
    }
    {
        const SrPpuFramePolicy policy = {
            .struct_size = sizeof(policy),
            .horizontal_mode = SR_PPU_HORIZONTAL_MARGIN_CENTERED,
        };
        check(RtlGameApplyPpuFramePolicy(&policy) == SR_RESULT_OK &&
                  ppu_frame_policy_count == 1,
              "direct PPU frame-policy adapter");
    }

    test_spc.x = 0x12u;
    g_apu_spc_dsp_write_hook(&test_apu, 0x74u, 0x09u);
    check(dsp_routing_count == 1 &&
              test_dsp.voiceBus[7] == RTL_AUDIO_VOICE_BUS_SFX,
          "DSP routing update application");
    memset(test_dsp.voiceBus, 0, sizeof(test_dsp.voiceBus));
    rtl_game_audio_state_loaded(&test_apu);
    check(state_routing_count == 1 &&
              test_dsp.voiceBus[0] == RTL_AUDIO_VOICE_BUS_MUSIC &&
              test_dsp.voiceBus[6] == RTL_AUDIO_VOICE_BUS_SFX,
          "state-loaded routing plan application");

    test_spc.pc = 0x1234u;
    test_spc.x = 0x12u;
    {
        uint8 value = 0x09u;
        check(!g_apu_spc_dsp_write_filter_hook(
                  &test_apu, 0x74u, &value) && extension_dsp_count == 1 &&
                  virtual_register_voice == 8 &&
                  virtual_register_address == 0x74u &&
                  virtual_register_value == 0x09u,
              "audio-extension DSP bridge");
    }
    g_spc_opcode_patch_hook(&test_spc, 0x1234u);
    check(extension_opcode_count == 1 && test_spc.pc == 0x4567u &&
              test_spc.x == 0x34u && test_spc.z,
          "audio-extension SPC mutation bridge");
    check(extension_filter_count == 0u, "old audio extent ignores filter tail");
    check(g_spc_opcode_cycle_hook(&test_spc, 0x1234u, 5) == 0,
          "audio-extension cycle bridge");
    {
        SaveLoadInfo info = {
            .func = transfer_extension_state,
            .saving = true,
            .portable = true,
        };
        g_apu_extra_saveload_hook(&test_apu, &info);
        check(extension_save_count == 1 && extension_saved_bytes == 4u,
              "audio-extension save bridge");
    }
    RtlApuLock();
    RtlAudioExtensionNotifyUploadLocked(0x1a94b8u);
    RtlApuUnlock();
    check(extension_upload_count == 1 && apu_lock_count == 1 &&
              apu_unlock_count == 1,
          "audio-extension upload lock bridge");

    check(SnesInit(NULL, 0) == &test_snes, "ROM-free initialization");
    check(free_count == 1, "reinitialization releases previous runner");
    check(initialize_count == 2, "ROM-free callback");
    check(abi_bind_count == 2 && abi_unbind_count == 1 &&
              abi_bound_runner == (SrRunnerHandle *)(void *)&test_snes,
          "runner ABI rebind");
    check(ppu_reset_count == 1 && dma_reset_count == 1,
          "ROM-free device resets");
    check(g_sram_size == 2048, "ROM-free SRAM allocation");

    load_rom_success = false;
    check(SnesInit(test_rom, (int)sizeof(test_rom)) == NULL,
          "ROM load failure is reported");
    check(free_count == 3, "failed replacement releases both runner instances");
    check(abi_bind_count == 3 && abi_unbind_count == 3 &&
              abi_bound_runner == NULL,
          "failed initialization revokes runner ABI");
    check(g_snes == NULL && g_snes_cpu == NULL && g_ppu == NULL &&
              g_dma == NULL && g_rom == NULL && g_sram == NULL &&
              g_sram_size == 0,
          "failed initialization clears published state");
    load_rom_success = true;

    initialize_success = false;
    check(SnesInit(test_rom, (int)sizeof(test_rom)) == NULL,
          "game initialization failure is reported");
    check(free_count == 4 && initialize_count == 3 &&
              abi_bind_count == 4 && abi_unbind_count == 4,
          "failed game initialization revokes runner services");
    initialize_success = true;

    check(SnesInit(test_rom, (int)sizeof(test_rom)) == &test_snes,
          "runner can initialize after failure");
    SnesShutdown();
    check(free_count == 5 && g_snes == NULL,
          "explicit shutdown is idempotent and clears runner");
    check(RtlGamePpuDisplayState() == 0u,
          "PPU display-state adapter is safe without a runner");
    {
        const SrPpuFramePolicy policy = {
            .struct_size = sizeof(policy),
            .horizontal_mode = SR_PPU_HORIZONTAL_MARGIN_CENTERED,
        };
        check(RtlGameApplyPpuFramePolicy(&policy) == SR_RESULT_UNAVAILABLE &&
                  ppu_frame_policy_count == 1,
              "PPU frame-policy adapter is safe without a runner");
    }
    check(abi_bind_count == 5 && abi_unbind_count == 5 &&
              abi_bound_runner == NULL,
          "runner ABI shutdown revoke");
    check(cpu_provider_bind_count == 5 && cpu_provider_unbind_count == 5 &&
              execution_provider_bind_count == 5 &&
              execution_provider_unbind_count == 5 &&
              ppu_service_bind_count == 5 &&
              ppu_service_unbind_count == 5 &&
              trace_bind_count == 5 && trace_unbind_count == 5 &&
              edge_digest_bind_count == 5 && edge_digest_unbind_count == 5,
          "runner-owned services are symmetrically revoked");
    SnesShutdown();
    check(free_count == 5, "repeated shutdown is harmless");

    RtlAudioExtensionConfigure(false);
    check(RtlRegisterGame(&module) == SR_RESULT_OK,
          "game module re-registration");
    check(!extended_voices_enabled &&
              g_apu_spc_dsp_write_filter_hook == NULL &&
              g_spc_opcode_patch_hook == NULL &&
              g_spc_opcode_cycle_hook == NULL &&
              g_apu_extra_saveload_hook == NULL,
          "disabled audio extension leaves no hot hooks");
    {
        RtlGameAudioApi filtered = audio;
        RtlGameModule filtered_module = module;
        filtered.struct_size = RTL_GAME_AUDIO_API_V4_SIZE;
        filtered_module.audio = &filtered;
        RtlAudioExtensionConfigure(true);
        check(RtlRegisterGame(&filtered_module) == SR_RESULT_OK,
              "register optional audio opcode filter");
        test_spc.pc = 0x1234u; test_spc.x = 0x12u;
        g_spc_opcode_patch_hook(&test_spc, 0x9999u);
        check(extension_opcode_count == 1 && test_spc.pc == 0x1234u &&
                  extension_filter_count == 1u,
              "filter skips context and mutation for unrelated opcodes");
        g_spc_opcode_patch_hook(&test_spc, 0x1234u);
        check(extension_opcode_count == 2 && extension_filter_count == 2u &&
                  test_spc.pc == 0x4567u,
              "interested opcode retains mutable context");
        check(g_spc_opcode_cycle_hook(&test_spc, 0x1234u, 5) == 0,
              "opcode filtering does not remove cycle charging");
        filtered.extension_spc_opcode = NULL;
        check(RtlRegisterGame(&filtered_module) == SR_RESULT_INVALID_ARGUMENT,
              "reject filter without opcode callback");
        RtlAudioExtensionConfigure(false);
        check(RtlRegisterGame(&module) == SR_RESULT_OK,
              "restore process-lifetime audio table after filter test");
    }
    {
        RtlGameAudioApi handshake = {
            .struct_size = RTL_GAME_AUDIO_API_V5_SIZE,
            .capabilities = RTL_GAME_AUDIO_CAP_PRESENTATION,
            .apu_port_write_is_handshaked = test_handshaked_port,
        };
        RtlGameModule handshake_module = module;
        handshake_module.audio = &handshake;
        check(RtlRegisterGame(&handshake_module) == SR_RESULT_OK,
              "register explicit handshaked-port timing policy");
        handshake.struct_size = RTL_GAME_AUDIO_API_V4_SIZE;
        check(RtlRegisterGame(&handshake_module) == SR_RESULT_INVALID_ARGUMENT,
              "old table extent cannot advertise handshake-only presentation");
        handshake.struct_size = RTL_GAME_AUDIO_API_V5_SIZE;
        handshake.apu_port_write_is_handshaked = NULL;
        check(RtlRegisterGame(&handshake_module) == SR_RESULT_INVALID_ARGUMENT,
              "handshake-only presentation requires its callback");
        check(RtlRegisterGame(&module) == SR_RESULT_OK,
              "restore process-lifetime audio table after handshake test");
    }
}

static void test_indirect_pointer(void) {
    g_snes_cpu = &test_cpu;
    test_cpu.db = 0x7eu;
    g_ram[0x20] = 0x34u;
    g_ram[0x21] = 0x82u;
    check(IndirPtrDB(0x20u, 2u) == &g_ram[0x8236],
          "WRAM indirect pointer");
    test_cpu.db = 0x01u;
    check(IndirPtrDB(0x20u, 2u) == &test_rom[0x8236],
          "ROM indirect pointer");
    g_ram[0xff] = 0xfeu;
    g_ram[0x00] = 0x1fu;
    check(IndirPtrDB(0xffu, 1u) == &g_ram[0x1fff],
          "direct-page pointer byte wrap");
}

static void test_block_history(void) {
    CpuState cpu;
    uint32 output[4];
    memset(&cpu, 0, sizeof(cpu));
    g_sr_block_index = 0u;
    cpu.X = 0x4567u;
    cpu.S = 0x01e0u;
    cpu.m_flag = 1u;
    cpu.x_flag = 0u;
    cpu_trace_block(&cpu, 0x123456u);
    cpu_trace_block(&cpu, 0x234567u);
    check(sr_block_history_available() == 2,
          "block history available count");
    check(sr_block_history(output, 4) == 2, "block history count");
    check(output[0] == 0x123456u && output[1] == 0x234567u,
          "block history order");
    check(sr_block_history(output, 1) == 1 &&
              sr_block_history_available() == 2,
          "block history reports truncated copy");
    check(output[0] == 0x234567u,
          "truncated block history keeps newest window");
    check(g_sr_block_aux[0] == 0x14567u && g_sr_block_stack[0] == 0x01e0u,
          "block register metadata");
    g_sr_block_index = kRuntimeBlockTraceRingCapacity + 7u;
    check(sr_block_history_available() == kRuntimeBlockTraceRingCapacity,
          "block history available count caps at ring capacity");
    g_sr_block_index = 2u;
}

static void test_stack_and_tailcalls(void) {
    uint16 entry_stack = 0u;
    uint8 hrv = 0u;
    g_recomp_stack_top = 0;
    g_recomp_push_count = 0;
    RecompStackPush("outer");
    RecompStackPush("inner");
    check(g_recomp_stack_top == 2 && g_recomp_push_count == 2,
          "recomp stack push");
    check(strcmp(g_last_recomp_func, "inner") == 0, "last function on push");
    RecompStackPop();
    check(g_recomp_stack_top == 1 && strcmp(g_last_recomp_func, "outer") == 0,
          "recomp stack pop");

    cpu_tailcall_inherit_return_context(0x01d0u, 1u);
    check(cpu_take_tailcall_return_context(&entry_stack, &hrv) == 1 &&
          entry_stack == 0x01d0u && hrv == 1u, "tailcall inherited context");
    check(cpu_take_tailcall_return_context(NULL, NULL) == 0,
          "tailcall context is one-shot");
    cpu_tailcall_request(0xff123456u, 0x01c0u, 0xaa654321u);
    check(g_tailcall_pc24 == 0x123456u && g_tailcall_miss_s == 0x01c0u &&
          g_tailcall_src24 == 0x654321u, "tailcall request masking");
    /* A branch-only HLE can be entered below a pushed target. Reusing live S
     * instead of the wrapper's inherited context loses the outer host return. */
    for (unsigned paired = 0; paired < 2; ++paired) {
        g_cpu_entry_s[0] = 0x01fdu;
        g_cpu_entry_hrv[0] = (uint8)paired;
        check(cpu_hle_tailcall_request(0xff009e0eu, 0xaa009de1u), "HLE tail queued");
        check(g_tailcall_pc24 == 0x009e0eu && g_tailcall_miss_s == 0x01fdu &&
              g_tailcall_src24 == 0x009de1u, "HLE tail inherits original stack");
        check(g_recomp_stack_top == 1, "HLE wrapper retains its own pop");
        check(cpu_take_tailcall_return_context(&entry_stack, &hrv) &&
              entry_stack == 0x01fdu && hrv == paired, "HLE paired/unpaired context");
    }
    RecompStackPop();
    check(!cpu_hle_tailcall_request(0x1234u, 0x5678u), "HLE tail requires wrapper");
    check(!cpu_take_tailcall_return_context(NULL, NULL) &&
          g_tailcall_pc24 == 0x009e0eu, "rejected HLE tail leaves state alone");
}

static void test_native_continuation_context(void) {
    CpuState cpu = {0};
    enum { kOwnerStack = 0x1ff0, kLiveStack = 0x1fed, kLiveBank = 0x80, kObservedBank = 1,
           kFooter = 0x00a100, kSource = 0x008100 };
    WatchdogFrameStart();
    check(!cpu_hle_native_continuation_request(&cpu, kFooter, kSource),
          "native continuation requires a generated wrapper");
    RecompStackPush("native-continuation-owner");
    for (uint8 inherited = 0; inherited < 2; ++inherited) {
        for (uint8 live = 0; live < 2; ++live) {
            uint16 entry = 0;
            uint8 hrv = 0;
            cpu.S = kLiveStack;
            cpu.host_return_valid = live;
            cpu.PB = kLiveBank;
            g_cpu_entry_s[0] = kOwnerStack;
            g_cpu_entry_hrv[0] = inherited;
            check(cpu_hle_native_continuation_request(&cpu, kFooter, kSource),
                  "native continuation request accepted");
            check(cpu.S == kLiveStack && cpu.host_return_valid == live && cpu.PB == kLiveBank &&
                  g_tailcall_miss_s == kOwnerStack && g_recomp_stack_top == 1,
                  "request captures ownership without changing native transport");
            cpu.host_return_valid = !live; /* dispatcher publication is displaced */
            cpu.PB = 0;
            sr_apply_native_continuation_transport(&cpu);
            check(cpu.PB == kLiveBank && cpu.host_return_valid == live &&
                  sr_tailcall_context_token() != 0,
                  "entry transport restores PB/hint without consuming ownership");
            cpu.PB = kObservedBank;
            cpu.host_return_valid = !live;
            check(cpu_take_tailcall_entry_context(&cpu, &entry, &hrv) &&
                  entry == kOwnerStack && hrv == inherited &&
                  cpu.host_return_valid == !live && cpu.PB == kObservedBank,
                  "ownership consumption preserves later entry-observer transport edits");
            check(!cpu_take_tailcall_entry_context(&cpu, &entry, &hrv),
                  "native continuation context is one-shot");
            cpu.PB = kLiveBank;
            cpu.host_return_valid = live;
            check(cpu_hle_native_continuation_request(&cpu, kFooter, kSource),
                  "direct entry-consumer context queued");
            cpu.PB = 0;
            cpu.host_return_valid = !live;
            check(cpu_take_tailcall_entry_context(&cpu, &entry, &hrv) &&
                  entry == kOwnerStack && hrv == inherited &&
                  cpu.host_return_valid == live && cpu.PB == kLiveBank,
                  "direct entry consumer applies native transport before consuming ownership");
            cpu_tailcall_inherit_return_context(kOwnerStack, inherited);
            cpu.host_return_valid = live;
            cpu.PB = kObservedBank;
            sr_apply_native_continuation_transport(&cpu);
            check(cpu.PB == kObservedBank && cpu.host_return_valid == live,
                  "legacy context leaves dispatcher transport untouched before entry");
            check(cpu_take_tailcall_entry_context(&cpu, &entry, &hrv) &&
                  cpu.host_return_valid == inherited && cpu.PB == kObservedBank,
                  "legacy entry context keeps ownership-as-live behavior");
        }
    }
    check(!cpu_hle_native_continuation_request(NULL, kFooter, kSource) &&
          !cpu_take_tailcall_return_context(NULL, NULL),
          "null request is rejected without creating context");
    check(cpu_hle_native_continuation_request(&cpu, kFooter, kSource),
          "native request for cleanup");
    const uint64 token = sr_tailcall_context_token();
    check(!cpu_take_tailcall_entry_context(NULL, NULL, NULL) &&
          sr_tailcall_context_token() == token, "null consumer leaves context intact");
    sr_inherit_native_continuation_context(kLiveStack, 0, 1, kLiveBank);
    sr_discard_tailcall_context(token);
    check(cpu_take_tailcall_return_context(NULL, NULL),
          "stale cleanup token cannot erase an escaping new request");
    RecompStackPop();
}

static void test_ancestor_skip(void) {
    g_recomp_stack_top = 4;
    g_cpu_entry_s[0] = 0x01ffu;
    g_cpu_entry_s[1] = 0x01fdu;
    g_cpu_entry_s[2] = 0x01fbu;
    g_cpu_entry_s[3] = 0x01f9u;
    memset(g_cpu_entry_hrv, 0, 4);
    check(cpu_resolve_ancestor_skip(0x01fdu) == 2,
          "nearest ancestor distance");
    g_cpu_entry_hrv[2] = 1u;
    check(cpu_resolve_ancestor_skip(0x01fdu) == 2,
          "hardware-stack ancestor crosses paired host frame");
    check(cpu_resolve_ancestor_skip(0x01fbu) == 1,
          "nearest paired frame remains a valid target");
}

static unsigned poll_calls, poll_block_calls;
static uint32_t poll_expected_address, poll_expected_width;
static void poll_checkpoint(CpuState *cpu, uint32_t pc24) {
    (void)pc24;
    ++poll_block_calls;
    cpu_poll_wait(cpu, 0x123456u, 0x000010u, 1u);
}
static void poll_wait(CpuState *cpu, uint32_t pc24,
                      uint32_t address, uint32_t width) {
    CpuState saved = *cpu;
    ++poll_calls;
    check(pc24 == 0x123456u && address == poll_expected_address &&
              width == poll_expected_width, "poll callback masked metadata");
    check(g_recomp_stack_top == 1, "poll keeps active frame");
    RecompStackPush("poll-interrupt");
    cpu->S -= 4u; cpu->A = 0x3412u;
    WatchdogFrameStart();
    RtlAudioExtensionConfigure(false);
    cpu_trace_block(cpu, 0x008000u);
    cpu_poll_wait(cpu, 0x123456u, address, width);
    ++g_ram[0x20];
    RecompStackPop();
    *cpu = saved;
    g_last_recomp_func = "interrupt-exit";
}
static void test_poll_wait(void) {
    static const RtlGameIdentity identity = {
        .struct_size = RTL_GAME_IDENTITY_V1_SIZE,
        .game_id = "poll-test", .display_name = "Poll test", .save_name_prefix = "poll-test",
    };
    static RtlGameExecutionApi execution = {
        .struct_size = RTL_GAME_EXECUTION_API_V3_SIZE, .run_frame = run_frame,
        .execution_checkpoint = poll_checkpoint, .poll_wait = poll_wait,
    };
    static const RtlGameModule module = {
        .abi_version = RTL_GAME_MODULE_ABI_VERSION, .struct_size = RTL_GAME_MODULE_V2_SIZE,
        .capabilities = RTL_GAME_MODULE_CAP_IDENTITY | RTL_GAME_MODULE_CAP_EXECUTION,
        .identity = &identity, .execution = &execution,
    };
    CpuState cpu = {0}; cpu.ram=g_ram; cpu.S=0x1ff0u; cpu.A=0x9876u;
    check(RTL_GAME_EXECUTION_API_V3_SIZE == offsetof(RtlGameExecutionApi, poll_wait),
          "execution v3 prefix unchanged");
    check(RtlRegisterGame(&module)==SR_RESULT_OK, "register old poll extent");
    cpu_poll_wait(&cpu,0x123456u,0x10u,1u);
    check(poll_calls==0u,"v3 extent ignores populated poll pointer");
    execution.struct_size=RTL_GAME_EXECUTION_API_V4_SIZE;
    check(RtlRegisterGame(&module)==SR_RESULT_OK,"register poll extent");
    RecompStackPush("poll-mainline");
    const uint32_t reads[][2]={{0x10,1},{0x801ffe,2},{0xbf1000,1},{0x7e9000,2},{0x7ffffe,2}};
    unsigned count=0; g_ram[0x20]=0;
    for(unsigned round=0;round<2000u;round++) for(unsigned i=0;i<sizeof(reads)/sizeof(reads[0]);i++) {
        poll_expected_address=reads[i][0]; poll_expected_width=reads[i][1];
        cpu_poll_wait(&cpu,0xff123456u,0xff000000u|reads[i][0],reads[i][1]);
        ++count;
        check(cpu.S==0x1ff0u && cpu.A==0x9876u && g_recomp_stack_top==1 &&
                  strcmp(g_last_recomp_func,"poll-mainline")==0,
              "poll restores CPU and active trace context");
    }
    check(poll_calls==count && poll_block_calls==0u && g_ram[0x20]==(uint8_t)count,
          "poll callback exact count and no nested scheduling");
    const uint32_t denied[][2]={{0x1fff,2},{0x2140,1},{0x4210,1},{0x4212,1},
        {0x808000,1},{0x400010,1},{0x700010,1},{0x7fffff,2},{0x10,0},{0x10,3}};
    for(unsigned i=0;i<sizeof(denied)/sizeof(denied[0]);i++)
        cpu_poll_wait(&cpu,0x123456u,denied[i][0],denied[i][1]);
    cpu_poll_wait(NULL,0x123456u,0x10,1);
    cpu_trace_block(&cpu,0xabcdefu);
    check(poll_calls==count && poll_block_calls==1u,
          "MMIO/ROM/SRAM/wrap/bad widths rejected; checkpoint suppresses poll reentry");
    RecompStackPop(); execution.poll_wait=NULL; execution.execution_checkpoint=NULL;
    check(RtlRegisterGame(&module)==SR_RESULT_OK,"disable poll hook");
    cpu_poll_wait(&cpu,0x123456u,0x10,1);
    check(poll_calls==count,"null poll hook no-op");
}

static unsigned checkpoint_calls;
static unsigned checkpoint_depth;
static void execution_checkpoint(CpuState *cpu, uint32_t pc24) {
    CpuState interrupted = *cpu;
    ++checkpoint_depth;
    check(checkpoint_depth == 1u, "checkpoint cannot recursively enter itself");
    if (checkpoint_depth != 1u) { --checkpoint_depth; return; }
    ++checkpoint_calls;
    check(pc24 == 0x123456u, "checkpoint receives masked block PC");
    check(g_recomp_stack_top == 1, "checkpoint keeps active compiled frame");
    /* Synthetic interrupt work: nested blocks remain observable, scheduling
     * cannot recursively fire, CPU context is restored but memory writes live. */
    RecompStackPush("synthetic-interrupt");
    cpu->A = 0x4321u;
    cpu->S -= 4u;
    cpu->m_flag = 0u;
    PairedTailDriver *previous_owner = g_sr_paired_tail_owner;
    PairedTailDriver *sentinel = (PairedTailDriver *)(void *)cpu;
    g_sr_paired_tail_owner = sentinel;
    WatchdogFrameStart(); /* a host frame inside this still-active activation */
    check(g_sr_paired_tail_owner == sentinel,
          "synchronous checkpoints preserve pending continuation ownership");
    g_sr_paired_tail_owner = previous_owner;
    RtlAudioExtensionConfigure(false); /* refresh hooks without losing guard */
    cpu_trace_block(cpu, 0x008000u);
    ++g_ram[0x10];
    cpu_trace_block(cpu, 0x008010u);
    RecompStackPop();
    *cpu = interrupted;
    /* The checkpoint wrapper must also restore the suspended trace label. */
    g_last_recomp_func = "synthetic-interrupt-exit";
    --checkpoint_depth;
}

static void test_execution_checkpoint(void) {
    static const RtlGameIdentity identity = {
        .struct_size = RTL_GAME_IDENTITY_V1_SIZE,
        .game_id = "checkpoint-test", .display_name = "Checkpoint test",
        .save_name_prefix = "checkpoint-test",
    };
    static RtlGameExecutionApi execution = {
        .struct_size = RTL_GAME_EXECUTION_API_V2_SIZE,
        .run_frame = run_frame, .execution_checkpoint = execution_checkpoint,
    };
    static const RtlGameModule module = {
        .abi_version = RTL_GAME_MODULE_ABI_VERSION,
        .struct_size = RTL_GAME_MODULE_V2_SIZE,
        .capabilities = RTL_GAME_MODULE_CAP_IDENTITY | RTL_GAME_MODULE_CAP_EXECUTION,
        .identity = &identity, .execution = &execution,
    };
    CpuState cpu = {0};
    uint32_t history[3];
    check(RTL_GAME_EXECUTION_API_V2_SIZE ==
              offsetof(RtlGameExecutionApi, execution_checkpoint),
          "execution v2 prefix is unchanged");
    check(RtlRegisterGame(&module) == SR_RESULT_OK, "register old execution extent");
    cpu_trace_block(&cpu, 0x123456u);
    check(checkpoint_calls == 0u, "old table extent cannot enable appended hook");
    execution.struct_size = RTL_GAME_EXECUTION_API_V3_SIZE;
    check(RtlRegisterGame(&module) == SR_RESULT_OK, "register checkpoint extent");
    g_recomp_stack_top = 0;
    RecompStackPush("suspended-mainline");
    cpu.A = 0x1234u; cpu.X = 0x4567u; cpu.S = 0x1ff0u;
    cpu.P = CPU_P_M | CPU_P_I | CPU_P_C;
    cpu_p_to_mirrors(&cpu);
    cpu.host_return_valid = 1u; cpu.ram = g_ram;
    CpuState expected = cpu;
    g_ram[0x10] = 0;
    for (unsigned i = 0; i < 10000u; ++i) {
        cpu_trace_block(&cpu, 0xff123456u);
        /* Compare fields, not ABI padding (which structure assignment need
         * not preserve on every compiler/CPU architecture). */
        check(cpu.A == expected.A && cpu.X == expected.X && cpu.Y == expected.Y &&
                  cpu.S == expected.S && cpu.D == expected.D && cpu.DB == expected.DB &&
                  cpu.PB == expected.PB && cpu.P == expected.P &&
                  cpu.m_flag == expected.m_flag && cpu.x_flag == expected.x_flag &&
                  cpu.emulation == expected.emulation &&
                  cpu.host_return_valid == expected.host_return_valid &&
                  cpu._flag_N == expected._flag_N && cpu._flag_V == expected._flag_V &&
                  cpu._flag_Z == expected._flag_Z && cpu._flag_C == expected._flag_C &&
                  cpu._flag_I == expected._flag_I && cpu._flag_D == expected._flag_D &&
                  cpu.ram == expected.ram,
              "checkpoint resumes identical CPU state");
        check(g_recomp_stack_top == 1 &&
                  strcmp(g_last_recomp_func, "suspended-mainline") == 0,
              "repeated checkpoints do not accumulate activation frames");
    }
    check(checkpoint_calls == 10000u && g_ram[0x10] == (uint8_t)10000u,
          "each checkpoint's memory effect executes exactly once");
    check(sr_block_history(history, 3) == 3 && history[0] == 0x008000u &&
              history[1] == 0x008010u && history[2] == 0x123456u,
          "nested interrupt blocks precede resumed block in history");
    RecompStackPop();
    execution.execution_checkpoint = NULL;
    check(RtlRegisterGame(&module) == SR_RESULT_OK, "disable optional checkpoint");
    cpu_trace_block(&cpu, 0x123456u);
    check(checkpoint_calls == 10000u, "null hook leaves ordinary path alone");
}

/* Dispatch seam for this infrastructure-only unit. Actual registry lookup /
 * live M/X selection is covered by cpu_state_test; here model the generated
 * entry/return ABI and observe native driver nesting without game code. */
static unsigned tail_dispatch_depth, tail_max_depth, tail_steps, tail_child_calls;
static uint16 tail_expected_entry;
static uint8 tail_expected_hrv;
static uint16 adopt_owner_entry, adopt_stale_entry;
static unsigned adopt_continuations, adopt_nested, adopt_outer_continuations;
static unsigned hle_steps, hle_child_returns, hle_parent_resumes;
static unsigned native_yields;
/* First body of a transferred target: the token its prologue finds. */
enum { kTokenProbe = 0x009e00 };
static uint64 token_probe_seen;
static uint16 token_probe_entry;
static uint8 token_probe_hrv;
enum { kContinuationFooter = 0x00a100, kContinuationOutward = 0x00a200,
       kContinuationNoEntry = 0x00a300, kContinuationEscape = 0x00a400,
       kContinuationSource = 0x008100, kShortReturnBytes = 2 };
static unsigned continuation_bodies, continuation_outward_calls;
static uint16 continuation_expected_entry;
static uint8 continuation_expected_hrv, continuation_expected_live, continuation_expected_bank;
static int continuation_expected_depth;
static bool continuation_adoption;
enum { kSelectedContinuationPc = 0x00a500, kSelectedMirrorPc = 0x80a500,
       kSelectedLiveBank = 0x80, kSelectedWidths = 4,
       kSelectedLiteralStatus = CPU_P_D | CPU_P_I };
static unsigned selected_leaf_calls;
static uint8 selected_expected_width, selected_frame_bytes = kShortReturnBytes;
static bool selected_leaf_adoption, selected_deep_adoption;
static RecompReturn selected_result = RECOMP_RETURN_NORMAL;
static RecompReturn selected_leaf(CpuState *cpu);
static RecompReturn run_selected_leaf(CpuState *cpu, uint32 pc24,
        SrNativeContinuationLeaf leaf) {
    cpu->PB = (uint8)(pc24 >> 16);
    cpu->host_return_valid = 0;
    sr_apply_native_continuation_transport(cpu);
    return leaf(cpu);
}
static RecompReturn selected_leaf(CpuState *cpu) {
    check(cpu->PB == continuation_expected_bank &&
          cpu->host_return_valid == continuation_expected_live &&
          (((cpu->m_flag & 1u) << 1) | (cpu->x_flag & 1u)) == selected_expected_width &&
          cpu->P == kSelectedLiteralStatus,
          "selected source body entry retains contradictory live width and literal P");
    uint16 entry = cpu->S;
    uint8 hrv = cpu->host_return_valid;
    RecompStackPush("borrowed-source-footer-M1X1");
    check(cpu_take_tailcall_entry_context(cpu, &entry, &hrv) &&
          entry == continuation_expected_entry && hrv == continuation_expected_hrv &&
          g_recomp_stack_top == continuation_expected_depth,
          "borrowed source prologue consumes independent original ownership once");
    check(sr_take_native_continuation_leaf(kSelectedContinuationPc) == NULL,
          "borrowed selection was consumed before entry and cannot recurse");
    ++selected_leaf_calls;
    RecompStackPop();
    if (selected_result != RECOMP_RETURN_NORMAL) return selected_result;
    cpu->S = (uint16)(cpu->S + selected_frame_bytes);
    if (hrv) return RECOMP_RETURN_NORMAL;
    cpu_tailcall_request(kContinuationOutward, cpu->S, kContinuationSource);
    return RECOMP_RETURN_TAILCALL;
}
static RecompReturn selected_without_prologue(CpuState *cpu) {
    (void)cpu;
    ++selected_leaf_calls;
    return RECOMP_RETURN_NORMAL;
}
static RecompReturn selected_escape(CpuState *cpu) {
    ++selected_leaf_calls;
    sr_inherit_native_continuation_context(cpu->S, 0, 1, cpu->PB);
    sr_set_native_continuation_leaf(kContinuationOutward, selected_without_prologue);
    cpu_tailcall_request(kContinuationOutward, cpu->S, kContinuationSource);
    return RECOMP_RETURN_TAILCALL;
}
/* One actual body only: a prepared unpaired caller must receive its outward
 * token before any dispatch can execute the target under that caller. */
RecompReturn sr_dispatch_once_from(CpuState *cpu, uint32 pc24,
        uint16 miss_stack, uint32 source_pc24) {
    (void)miss_stack; (void)source_pc24;
    SrNativeContinuationLeaf leaf = sr_take_native_continuation_leaf(pc24);
    if (leaf != NULL) return run_selected_leaf(cpu, pc24, leaf);
    if (pc24 == kContinuationNoEntry) return RECOMP_RETURN_NORMAL;
    if (pc24 == kContinuationEscape) {
        sr_inherit_native_continuation_context(cpu->S, 0, 1, cpu->PB);
        cpu_tailcall_request(kContinuationOutward, cpu->S, kContinuationSource);
        return RECOMP_RETURN_TAILCALL;
    }
    if (pc24 == kContinuationOutward) {
        ++continuation_outward_calls;
        return RECOMP_RETURN_NORMAL;
    }
    check(pc24 == kContinuationFooter, "native continuation target");
    uint16 entry = cpu->S;
    uint8 hrv = 0;
    cpu->host_return_valid = 0;
    cpu->PB = 0;
    sr_apply_native_continuation_transport(cpu);
    check(cpu->PB == continuation_expected_bank &&
          cpu->host_return_valid == continuation_expected_live,
          "native footer entry observers see live PB/hint before prologue consumption");
    RecompStackPush("native-footer");
    check(cpu_take_tailcall_entry_context(cpu, &entry, &hrv) &&
          entry == continuation_expected_entry && hrv == continuation_expected_hrv &&
          cpu->host_return_valid == continuation_expected_live &&
          cpu->PB == continuation_expected_bank &&
          g_recomp_stack_top == continuation_expected_depth,
          "footer entry inherits ownership and independently restores live hint");
    ++continuation_bodies;
    cpu->S += kShortReturnBytes;
    RecompStackPop();
    if (hrv) return RECOMP_RETURN_NORMAL;
    cpu_tailcall_request(kContinuationOutward, cpu->S, kContinuationSource);
    return RECOMP_RETURN_TAILCALL;
}
static void native_frame_yield(void *context) {
    const int depth = g_recomp_stack_top;
    PairedTailDriver *driver = g_sr_paired_tail_driver;
    CpuReturnScope *scope = g_cpu_return_scope;
    WatchdogFrameStart();
    check(g_recomp_stack_top == depth && g_sr_paired_tail_driver == driver &&
          g_cpu_return_scope == scope, "native host ticks retain suspended return ownership");
    if (context != NULL) cpu_yield_execution(native_frame_yield, NULL);
    ++native_yields;
}
enum { kPhysicalDriver = 0x00b000u, kPhysicalFooter = 0x00b010u,
       kPhysicalChildDriver = 0x00b020u,
       kPhysicalOuterReturn = 0x80b3u, kPhysicalInnerReturn = 0xeacau };
/* These scopes belong to real linked call envelopes. No fixture-created scope
 * or desired ownership token substitutes for a physical return decision. */
static CpuReturnScope *physical_outer, *physical_inner;
static uint16 physical_base, physical_captured;
static RecompReturn physical_control;
static unsigned physical_calls;
static bool physical_changed, physical_prepared, physical_deep, physical_long;
static uint8 physical_live_hrv, physical_live_pb;

static RecompReturn physical_footer(CpuState *cpu) {
    uint16 entry = cpu->S;
    uint8 hrv = cpu->host_return_valid;
    check(cpu->host_return_valid == physical_live_hrv && cpu->PB == physical_live_pb &&
          cpu->P == 0xf5 && cpu->m_flag == 1 && cpu->x_flag == 0,
          "PF_SELECTED_BODY: exact body retains independent live transport/status/width");
    RecompStackPush("physical-child");
    check(cpu_take_tailcall_entry_context(cpu, &entry, &hrv), "PF_ENTRY_CONTEXT");
    check(g_cpu_return_scope == physical_inner &&
          g_cpu_return_scope->previous == physical_outer && g_recomp_stack_top == 3,
          "PF_NESTED_SCOPE: physical RTS precedes parent scope retirement");
    check(entry == physical_captured, "PF_CAPTURED_ENTRY: no surviving-driver substitution");
    check(hrv == 1, "PF_CAPTURED_HRV: retained child call pairing");
    check(sr_take_native_continuation_leaf(kPhysicalFooter) == NULL,
          "PF_SELECTOR_ONCE: consumed before physical entry");
    ++physical_calls;
    physical_control = sr_return_native(cpu, entry, hrv, kPhysicalFooter,
        "physical-child", -1, NULL, physical_long ? SR_RETURN_LONG : 0u);
    physical_end_order = ++physical_sequence;
    return physical_control;
}

static RecompReturn physical_complete(CpuState *cpu) {
    /* Change only live S after the real call captured ownership. */
    if (physical_changed) cpu->S = physical_outer->entry_stack;
    cpu->host_return_valid = physical_live_hrv;
    cpu->P = 0xf5;
    cpu->m_flag = 1;
    cpu->x_flag = 0;
    if (physical_prepared)
        return cpu_dispatch_physical_footer_from(cpu, kPhysicalFooter, physical_footer,
                                                  physical_captured, 1, kPhysicalFooter);
    RecompStackPush("physical-child");
    g_cpu_entry_s[g_recomp_stack_top - 1] = physical_captured;
    g_cpu_entry_hrv[g_recomp_stack_top - 1] = 1;
    check(cpu_hle_physical_footer_request(cpu, kPhysicalFooter,
          physical_footer, kPhysicalFooter), "PF_ROOT_REQUEST");
    RecompStackPop();
    return cpu_finish_hle_return(cpu, RECOMP_RETURN_TAILCALL, physical_captured, 1);
}

/* A real immediate call under a paired scan driver. The deep variant places
 * one more real dispatch driver below live S, without adding a fake call scope. */
static RecompReturn physical_parent(CpuState *cpu) {
    CpuReturnScope inner;
    uint16 parent_entry = cpu->S;
    uint8 parent_hrv = cpu->host_return_valid;
    uint8 saved_pb = 0;
    check(cpu_take_tailcall_entry_context(cpu, &parent_entry, &parent_hrv),
          "PF_PARENT_CONTEXT");
    RecompStackPush("physical-parent");
    physical_inner = &inner;
    const uint16 before = physical_long
        ? sr_call_enter_long(cpu, &inner, &saved_pb, 0x34, kPhysicalInnerReturn,
            kPhysicalInnerReturn + 1u, parent_entry, 0, 0, "physical-parent", kPhysicalDriver)
        : sr_call_enter(cpu, &inner, kPhysicalInnerReturn, kPhysicalInnerReturn + 1u,
            parent_entry, 0, 0, "physical-parent", kPhysicalDriver);
    physical_captured = cpu->S;
    physical_live_pb = cpu->PB;
    const RecompReturn result = physical_deep
        ? cpu_dispatch_paired_tail_from(cpu, kPhysicalChildDriver, physical_captured,
                                        1, kPhysicalDriver)
        : physical_complete(cpu);
    physical_leave_order = ++physical_sequence;
    const int leave = physical_long
        ? sr_call_leave_long(cpu, &inner, result, before, saved_pb)
        : sr_call_leave(cpu, &inner, result, before);
    check(physical_calls == 1 && physical_end_order < physical_leave_order,
          "PF_ROOT_COMPLETION: real RTS completes before child call leave");
    check(cpu->PB == (physical_long ? (physical_changed ? 0x23 : 0x12) : 0),
          "PF_LEAVE_BANK: ordinary long leave restores PB; owned propagation preserves PB");
    /* All following parent reads are separate from the selected child footer. */
    physical_recording = false;
    if (leave >= 0) {
        RecompStackPop();
        return (RecompReturn)leave;
    }
    return sr_return_native(cpu, parent_entry, parent_hrv, kPhysicalDriver,
        "physical-parent", -1, NULL, physical_long ? SR_RETURN_LONG : 0u);
}

static RecompReturn physical_dispatch(CpuState *cpu, uint32 pc24) {
    RecompReturn result;
    do {
        SrNativeContinuationLeaf leaf = sr_take_native_continuation_leaf(pc24);
        if (leaf != NULL) result = run_selected_leaf(cpu, pc24, leaf);
        else if (pc24 == kPhysicalChildDriver) {
            uint16 entry;
            uint8 hrv;
            check(cpu_take_tailcall_entry_context(cpu, &entry, &hrv) &&
                  entry == physical_captured && hrv == 1, "PF_DEEP_DRIVER_CONTEXT");
            result = physical_complete(cpu);
        } else {
            check(pc24 == kPhysicalDriver, "PF_DISPATCH_TARGET");
            if (pc24 != kPhysicalDriver) return RECOMP_RETURN_NORMAL;
            result = physical_parent(cpu);
        }
        if (result == RECOMP_RETURN_TAILCALL && g_sr_paired_tail_owner != NULL) break;
        pc24 = g_tailcall_pc24;
    } while (result == RECOMP_RETURN_TAILCALL);
    return result;
}

static void test_physical_footer_nested(void) {
    for (unsigned row = 0; row < 128; ++row) {
        CpuState cpu = {0};
        CpuReturnScope outer;
        uint8 saved_pb = 0;
        WatchdogFrameStart();
        physical_active = physical_recording = true;
        physical_changed = !(row & 1u);
        physical_prepared = (row & 2u) != 0;
        physical_deep = (row & 4u) != 0;
        physical_long = (row & 8u) != 0;
        physical_live_hrv = (row >> 4) & 1u;
        physical_base = row & 32u ? 0x01edu : 0x1efdu;
        physical_reads = physical_writes = physical_sequence = 0;
        physical_calls = physical_end_order = physical_leave_order = 0;
        physical_outer = &outer;
        cpu.S = physical_base;
        cpu.PB = physical_long ? 0x23 : 0;
        cpu.host_return_valid = (row >> 6) & 1u;
        RecompStackPush("physical-outer");
        g_cpu_entry_s[0] = physical_base;
        g_cpu_entry_hrv[0] = cpu.host_return_valid;
        const uint16 before = physical_long
            ? sr_call_enter_long(&cpu, &outer, &saved_pb, 0x12, kPhysicalOuterReturn,
                kPhysicalOuterReturn + 1u, cpu.S, 0, 0, "physical-outer", 0x0080b1u)
            : sr_call_enter(&cpu, &outer, kPhysicalOuterReturn, kPhysicalOuterReturn + 1u,
                cpu.S, 0, 0, "physical-outer", 0x0080b1u);
        const RecompReturn result = cpu_dispatch_paired_tail_from(&cpu, kPhysicalDriver,
            cpu.S, 1, kPhysicalDriver);
        const unsigned bytes = physical_long ? 3u : 2u;
        const uint16 return_s = physical_changed ? outer.entry_stack : physical_captured;
        const uint16 word = physical_changed ? kPhysicalOuterReturn : kPhysicalInnerReturn;
        check(physical_calls == 1 && physical_reads == bytes && physical_writes == 2u * bytes &&
              physical_read_address[0] == (uint16)(return_s + 1u) &&
              physical_read_address[1] == (uint16)(return_s + 2u) &&
              physical_read_value[0] == (uint8)word && physical_read_value[1] == (uint8)(word >> 8) &&
              (!physical_long || (physical_read_address[2] == (uint16)(return_s + 3u) &&
                physical_read_value[2] == (physical_changed ? 0x23 : 0x12))),
              "PF_ACTUAL_READS: real selected RTS/RTL frame bytes exactly once");
        const RecompReturn expected = physical_changed
            ? RECOMP_RETURN_OWNED_UNWIND : RECOMP_RETURN_NORMAL;
        check(physical_control == expected && result == expected &&
              g_cpu_owned_unwind_scope == (physical_changed ? &outer : NULL),
              "PF_PHYSICAL_OWNER: RTS/RTL selects real scope or immediate return");
        const int leave = physical_long
            ? sr_call_leave_long(&cpu, &outer, result, before, saved_pb)
            : sr_call_leave(&cpu, &outer, result, before);
        check(leave == -1 && cpu.S == physical_base &&
              outer.adjusted_return == physical_changed &&
              cpu.PB == (physical_long ? 0x23 : 0) &&
              g_cpu_owned_unwind_scope == NULL && g_cpu_return_scope == NULL &&
              g_recomp_stack_top == 1 && sr_tailcall_context_token() == 0 &&
              g_sr_paired_tail_driver == NULL && g_sr_paired_tail_owner == NULL &&
              g_cpu_entry_s[0] == physical_base && g_cpu_entry_hrv[0] == ((row >> 6) & 1u),
              "PF_OUTER_CONSUME: exactly one owning call resumes; root metadata survives");
        RecompStackPop();
        physical_active = physical_recording = false;
    }
}

RecompReturn cpu_dispatch_pc_from(CpuState *cpu, uint32 pc24,
        uint16 miss_stack, uint32 source_pc24) {
    if (physical_active) return physical_dispatch(cpu, pc24);
    SrNativeContinuationLeaf leaf = sr_take_native_continuation_leaf(pc24);
    if (leaf != NULL) return run_selected_leaf(cpu, pc24, leaf);
    if (pc24 >= kContinuationFooter && pc24 <= kContinuationEscape)
        return sr_dispatch_once_from(cpu, pc24, miss_stack, source_pc24);
    if (pc24 == kTokenProbe) {
        token_probe_seen = sr_tailcall_context_token();
        uint16 entry = cpu->S;
        uint8 hrv = 0;
        cpu->host_return_valid = 0;
        check(cpu_take_tailcall_entry_context(cpu, &entry, &hrv) == 1,
              "token probe inherits return context");
        token_probe_entry = entry;
        token_probe_hrv = hrv;
        return RECOMP_RETURN_NORMAL;
    }
    (void)miss_stack; (void)source_pc24;
    ++tail_dispatch_depth;
    if (tail_dispatch_depth > tail_max_depth) tail_max_depth = tail_dispatch_depth;
    RecompReturn result = RECOMP_RETURN_NORMAL;
    do {
        leaf = sr_take_native_continuation_leaf(pc24);
        if (leaf != NULL) {
            result = run_selected_leaf(cpu, pc24, leaf);
            break;
        }
        if (pc24 == 0x00deadu) break; /* registry miss: no prologue consumes context */
        uint16 entry = cpu->S;
        uint8 hrv = 0; /* registry dispatch deliberately clears host_return_valid */
        cpu->host_return_valid = 0;
        check(cpu_take_tailcall_entry_context(cpu, &entry, &hrv) == 1,
              "paired registry entry inherits return context");
        RecompStackPush("split-body");
        if (pc24 == 0x009c00u) {
            /* A conditional HLE's branch must complete a nested paired call
             * before the surrounding controller resumes its next instruction. */
            if (hle_steps == 0) {
                const uint16 before = cpu->S;
                cpu->S -= 2u;
                const uint16 child_entry = cpu->S;
                RecompStackPush("nested-hle-wrapper");
                g_cpu_entry_s[g_recomp_stack_top - 1] = child_entry;
                g_cpu_entry_hrv[g_recomp_stack_top - 1] = 1;
                check(cpu_hle_tailcall_request(0x009d00u, 0x009c10u), "nested HLE branch queued");
                RecompStackPop();
                check(cpu_finish_hle_return(cpu, RECOMP_RETURN_TAILCALL, child_entry, 1) == RECOMP_RETURN_NORMAL &&
                      cpu->S == before && hle_child_returns == 1u,
                      "nested HLE continuation returns to the exact paired host caller");
                ++hle_parent_resumes;
            }
            if (++hle_steps < 10000u) {
                g_cpu_entry_s[g_recomp_stack_top - 1] = entry;
                g_cpu_entry_hrv[g_recomp_stack_top - 1] = hrv;
                check(cpu_hle_tailcall_request(0x009c00u, pc24), "HLE chain branch queued");
                RecompStackPop();
                result = cpu_finish_hle_return(cpu, RECOMP_RETURN_TAILCALL, entry, hrv);
            } else {
                RecompStackPop(); cpu->S = (uint16)(entry + 3u);
                result = RECOMP_RETURN_NORMAL;
            }
        } else if (pc24 == 0x009d00u) {
            ++hle_child_returns;
            RecompStackPop(); cpu->S = (uint16)(entry + 2u);
        } else if (pc24 == 0x009000u) {
            cpu_yield_execution(native_frame_yield, cpu);
            check(entry == tail_expected_entry && hrv == tail_expected_hrv,
                  "split bodies keep original entry S and host pairing");
            check(cpu->m_flag == (tail_steps & 1u), "live width retained across split tail");
            if (tail_steps == 5000u) {
                uint16 before = cpu->S;
                cpu->S -= 2u; /* a genuine nested JSR must keep its own driver */
                check(cpu_dispatch_paired_tail_from(cpu, 0x009100u, cpu->S, 1u, pc24) == RECOMP_RETURN_NORMAL,
                      "nested child returns to its own caller");
                cpu->S = before;
                ++tail_child_calls;
            }
            if (tail_steps++ < 10000u) {
                cpu->m_flag = (uint8)(tail_steps & 1u);
                RecompStackPop();
                result = cpu_dispatch_paired_tail_from(cpu, pc24, entry, hrv, pc24);
            } else {
                RecompStackPop();
                cpu->S = (uint16)(entry + 3u); /* original RTL, exactly once */
                result = RECOMP_RETURN_NORMAL;
            }
        } else if (pc24 == 0x009400u) {
            check(entry == adopt_owner_entry && hrv == 1u, "owner body inherits its driver context");
            RecompStackPush("owner-jsr-site");
            cpu->S -= 2u; /* JSR pushes the child's return word */
            uint16 child_entry = cpu->S;
            RecompStackPush("child");
            cpu->S += 2u; /* the child PLA discards that word, then jumps into caller code */
            unsigned depth = tail_dispatch_depth;
            if (selected_leaf_adoption) {
                cpu->host_return_valid = 0;
                cpu->PB = kSelectedLiveBank;
                result = cpu_dispatch_native_continuation_leaf_from(cpu, 0x009500u,
                    selected_leaf, child_entry, 1u, 0x009400u);
            } else if (continuation_adoption) {
                cpu->host_return_valid = 0;
                result = cpu_dispatch_native_continuation_from(cpu, 0x009500u,
                    child_entry, 1u, 0x009400u);
            } else {
                result = cpu_dispatch_paired_tail_from(cpu, 0x009500u,
                    child_entry, 1u, 0x009400u);
            }
            check(result == RECOMP_RETURN_TAILCALL && tail_dispatch_depth == depth &&
                      g_tailcall_pc24 == 0x009500u && cpu->S == adopt_owner_entry,
                  "a stale requester at the owner's native S transfers without nesting");
            RecompStackPop();
            RecompStackPop();
            RecompStackPop();
        } else if (pc24 == 0x009500u) {
            check(entry == adopt_owner_entry && hrv == 1u,
                  "the adopted transfer restores the owner's entry S and host pairing");
            if (continuation_adoption)
                check(cpu->host_return_valid == 0,
                      "adoption preserves live hint independently of surviving ownership");
            ++adopt_continuations;
            RecompStackPop();
            cpu->S = (uint16)(entry + 3u); /* the owner's single RTL */
            result = RECOMP_RETURN_NORMAL;
        } else if (pc24 == 0x009800u) {
            check(entry == adopt_owner_entry && hrv == 1u, "outer owner body inherits its driver context");
            RecompStackPush("owner-jsr-site");
            cpu->S -= 2u; /* JSR frame for the callee */
            uint16 callee_entry = cpu->S;
            RecompStackPush("callee");
            cpu->S -= 2u; /* PEA continuation-1, then an indirect JMP */
            result = cpu_dispatch_paired_tail_from(cpu, 0x009900u, callee_entry, 1u, 0x009800u);
            check(result == RECOMP_RETURN_TAILCALL && g_sr_paired_tail_owner != NULL &&
                      g_tailcall_pc24 == 0x009b00u,
                  "a transfer adopted through a dead inner driver propagates outward");
            RecompStackPop();
            RecompStackPop();
            RecompStackPop();
        } else if (pc24 == 0x009900u) {
            check(entry == (uint16)(adopt_owner_entry - 2u), "the envelope target keeps the callee context");
            RecompStackPop();
            cpu->S += 2u; /* RTS pops the pushed continuation */
            result = cpu_dispatch_paired_tail_from(cpu, 0x009a00u, entry, hrv, 0x009900u);
        } else if (pc24 == 0x009a00u) {
            check(entry == (uint16)(adopt_owner_entry - 2u), "the callee continuation runs under its own driver");
            RecompStackPop();
            cpu->S += 2u; /* PLA drops the callee's JSR frame; code jumps into its caller */
            if (selected_deep_adoption) {
                cpu->host_return_valid = 0;
                cpu->PB = kSelectedLiveBank;
                result = cpu_dispatch_native_continuation_leaf_from(cpu, 0x009b00u,
                    selected_leaf, entry, hrv, 0x009a00u);
            } else {
                result = cpu_dispatch_paired_tail_from(cpu, 0x009b00u,
                    entry, hrv, 0x009a00u);
            }
        } else if (pc24 == 0x009b00u) {
            check(entry == adopt_owner_entry && hrv == 1u,
                  "the adopted outer transfer restores the owner's entry S and host pairing");
            ++adopt_outer_continuations;
            RecompStackPop();
            cpu->S = (uint16)(entry + 3u);
            result = RECOMP_RETURN_NORMAL;
        } else if (pc24 == 0x009700u) {
            RecompStackPush("owner-jsr-site");
            cpu->S -= 2u;
            adopt_stale_entry = cpu->S;
            RecompStackPush("child");
            cpu->S += 1u; /* a partial pull leaves native S below the owner's entry */
            check(cpu_dispatch_paired_tail_from(cpu, 0x009600u, adopt_stale_entry, 1u, 0x009700u) == RECOMP_RETURN_NORMAL &&
                      adopt_nested == 1u,
                  "a requester not exactly at the owner's entry keeps an ordinary nested driver");
            cpu->S += 1u;
            RecompStackPop();
            RecompStackPop();
            RecompStackPop();
            cpu->S = (uint16)(entry + 3u);
            result = RECOMP_RETURN_NORMAL;
        } else if (pc24 == 0x009600u) {
            check(entry == adopt_stale_entry, "the nested driver keeps the requester's own context");
            ++adopt_nested;
            RecompStackPop();
            result = RECOMP_RETURN_NORMAL;
        } else {
            check(pc24 == 0x009100u && entry == (uint16)(tail_expected_entry - 3u),
                  "nested JSR uses distinct hardware frame");
            RecompStackPop();
            cpu->S += 2u;
            result = RECOMP_RETURN_NORMAL;
        }
        if (result == RECOMP_RETURN_TAILCALL && g_sr_paired_tail_owner != NULL) break;
        if (result == RECOMP_RETURN_TAILCALL) pc24 = g_tailcall_pc24;
    } while (result == RECOMP_RETURN_TAILCALL);
    --tail_dispatch_depth;
    return result;
}

static void test_outlined_tail_transfer(void) {
    CpuState cpu = {0};
    cpu.PB = 0x95u;
    cpu.host_return_valid = 1u;
    cpu.S = 0x1fa0u;
    RecompStackPush("generated-split-tail");
    const uint32 source = 0x159002u;
    check(sr_tail_transfer(&cpu, 0x1fa2u, 0x10090f0u, source) == RECOMP_RETURN_TAILCALL,
          "outlined unpaired tail yields to its existing driver");
    check(g_tailcall_pc24 == 0x9590f0u && g_tailcall_src24 == source &&
              g_tailcall_miss_s == 0x1fa2u && g_recomp_stack_top == 0 &&
              cpu.host_return_valid == 0u && cpu.S == 0x1fa0u,
          "outlined unpaired tail uses live PB and retains inherited S");
    uint16 stack;
    uint8 hrv;
    check(cpu_take_tailcall_return_context(&stack, &hrv) && stack == 0x1fa2u && hrv == 0u,
          "outlined unpaired tail publishes the original return context");
}

static void test_paired_tail_driver(void) {
    CpuState cpu = {0};
    WatchdogFrameStart();
    RecompStackPush("jsl-caller");
    cpu.S = 0x1fecu; cpu.m_flag = 0;
    tail_expected_entry = cpu.S;
    tail_expected_hrv = 1;
    /* A split after a temporary push must inherit entry S, not current S. */
    --cpu.S;
    RecompStackPush("generated-split-tail");
    check(sr_tail_transfer(&cpu, 0x10000u | tail_expected_entry, 0x1009000u, 0x008000u) ==
              RECOMP_RETURN_NORMAL,
          "outlined paired tail returns the chain to the active caller");
    check(tail_steps == 10001u && tail_child_calls == 1u && tail_max_depth == 2u &&
              tail_dispatch_depth == 0u && g_recomp_stack_top == 1 &&
              cpu.S == (uint16)(tail_expected_entry + 3u) && native_yields == 20002u,
          "long tail chains are flat; only genuine nested calls add a driver");
    check(cpu_take_tailcall_return_context(NULL, NULL) == 0,
          "completed tail leaves no pending context");
    (void)cpu_dispatch_paired_tail_from(&cpu, 0x00deadu, 0x1234u, 1u, 0x008000u);
    check(cpu_take_tailcall_return_context(NULL, NULL) == 0,
          "missing body cannot poison a later unrelated entry");
    RecompStackPop();
    cpu_yield_execution(NULL, NULL);
    RecompStackPush("abandoned-after-yield");
    WatchdogFrameStart();
    check(g_recomp_stack_top == 0, "yield guard restores ordinary fresh-frame cleanup");
}

static void test_hle_tail_return(void) {
    CpuState cpu = {0};
    cpu.S = 0x1fe0u;
    RecompStackPush("hle-host-caller");
    RecompStackPush("hle-wrapper");
    g_cpu_entry_s[g_recomp_stack_top - 1] = cpu.S;
    g_cpu_entry_hrv[g_recomp_stack_top - 1] = 1;
    check(cpu_hle_tailcall_request(0x009c00u, 0x008000u), "paired HLE root branch queued");
    RecompStackPop();
    tail_max_depth = 0;
    check(cpu_finish_hle_return(&cpu, RECOMP_RETURN_TAILCALL, cpu.S, 1) == RECOMP_RETURN_NORMAL,
          "paired HLE root completes before returning to its host caller");
    check(hle_steps == 10000u && hle_child_returns == 1u && hle_parent_resumes == 1u &&
          tail_max_depth == 2u && g_recomp_stack_top == 1 && cpu.S == 0x1fe3u,
          "HLE branches are flat, genuine nested calls isolated, native return popped once");
    check(!cpu_take_tailcall_return_context(NULL, NULL), "HLE paired completion clears context");
    RecompStackPush("unpaired-hle");
    g_cpu_entry_s[g_recomp_stack_top - 1] = cpu.S;
    g_cpu_entry_hrv[g_recomp_stack_top - 1] = 0;
    check(cpu_hle_tailcall_request(0x009c00u, 0x008000u), "unpaired HLE branch queued");
    RecompStackPop();
    check(cpu_finish_hle_return(&cpu, RECOMP_RETURN_TAILCALL, cpu.S, 0) == RECOMP_RETURN_TAILCALL &&
          hle_steps == 10000u, "unpaired HLE branch stays with outer dispatcher");
    check(cpu_take_tailcall_return_context(NULL, NULL), "unpaired HLE context survives");
    cpu_tailcall_inherit_return_context(0x1fc0u, 1);
    cpu_tailcall_request(0x009d00u, 0x1fc0u, 0x008123u);
    check(cpu_finish_hle_return(&cpu, RECOMP_RETURN_TAILCALL, cpu.S, 1) == RECOMP_RETURN_TAILCALL &&
          hle_child_returns == 1u, "escaped native child's tail is not an owned HLE branch");
    check(cpu_take_tailcall_return_context(NULL, NULL), "escaped child keeps its context");
    RecompStackPush("owned-hle");
    g_cpu_entry_s[g_recomp_stack_top - 1] = cpu.S;
    g_cpu_entry_hrv[g_recomp_stack_top - 1] = 1;
    check(cpu_hle_tailcall_request(0x009d00u, 0x008000u), "owned HLE branch queued");
    check(cpu_finish_hle_return(&cpu, RECOMP_RETURN_TAILCALL, cpu.S, 1) == RECOMP_RETURN_TAILCALL &&
          hle_child_returns == 1u, "a different activation cannot consume an owned HLE branch");
    RecompStackPop();
    check(cpu_finish_hle_return(&cpu, RECOMP_RETURN_OWNED_UNWIND, cpu.S, 1) == RECOMP_RETURN_OWNED_UNWIND &&
          !cpu_take_tailcall_return_context(NULL, NULL), "aborted HLE request does not poison a later call");
    for (unsigned result = RECOMP_RETURN_NORMAL; result <= RECOMP_RETURN_OWNED_UNWIND; ++result)
        check(cpu_finish_hle_return(&cpu, (RecompReturn)result, cpu.S, 1) == (RecompReturn)result,
              "non-owned HLE returns propagate unchanged");
    RecompStackPop();
}

/* Serial of a fresh install, so each leg is measured from its own start. */
static uint64 token_probe_baseline(void) {
    cpu_tailcall_inherit_return_context(0x1f00u, 0);
    const uint64 base = sr_tailcall_context_token();
    (void)cpu_take_tailcall_return_context(NULL, NULL);
    return base;
}

/* The token the target sees for one transfer, as installs since the baseline.
 * HLE: the hook requests, then its wrapper finishes. Generated: the emitted
 * runtimeTailStatement shape (or the native continuation call). HRV0 returns
 * the tail to the outer dispatcher, which runs the target. */
static uint64 probe_transfer_token(bool hle, bool native, uint8 hrv) {
    CpuState cpu = {0};
    cpu.S = 0x1fe0u;
    RecompStackPush("probe-host-caller");
    const uint64 base = token_probe_baseline();
    token_probe_seen = 0;
    token_probe_entry = 0;
    token_probe_hrv = 0xff;
    RecompStackPush(hle ? "probe-hle-wrapper" : "probe-generated-body");
    g_cpu_entry_s[g_recomp_stack_top - 1] = cpu.S;
    g_cpu_entry_hrv[g_recomp_stack_top - 1] = hrv;
    RecompReturn result;
    if (hle) {
        check(native ? cpu_hle_native_continuation_request(&cpu, kTokenProbe, 0x008000u)
                     : cpu_hle_tailcall_request(kTokenProbe, 0x008000u),
              "token probe HLE request queued");
        RecompStackPop();
        result = cpu_finish_hle_return(&cpu, RECOMP_RETURN_TAILCALL, cpu.S, hrv);
    } else if (native) {
        RecompStackPop();
        result = cpu_dispatch_native_continuation_from(&cpu, kTokenProbe, cpu.S, hrv,
                                                       0x008000u);
    } else if (!hrv) {
        cpu.host_return_valid = hrv;
        cpu_tailcall_inherit_return_context(cpu.S, hrv);
        cpu_tailcall_request(kTokenProbe, cpu.S, 0x008000u);
        RecompStackPop();
        result = RECOMP_RETURN_TAILCALL;
    } else {
        RecompStackPop();
        result = cpu_dispatch_paired_tail_from(&cpu, kTokenProbe, cpu.S, hrv, 0x008000u);
    }
    if (result == RECOMP_RETURN_TAILCALL)
        result = cpu_dispatch_pc_from(&cpu, g_tailcall_pc24, g_tailcall_miss_s,
                                      g_tailcall_src24);
    check(result == RECOMP_RETURN_NORMAL && token_probe_entry == 0x1fe0u &&
          token_probe_hrv == hrv && g_recomp_stack_top == 1 &&
          !cpu_take_tailcall_return_context(NULL, NULL),
          "token probe transfer completes once with the entry context");
    RecompStackPop();
    return token_probe_seen ? token_probe_seen - base : 0;
}

static void test_hle_tail_single_install(void) {
    check(probe_transfer_token(true, false, 1) == 1 &&
          probe_transfer_token(false, false, 1) == 1,
          "paired HLE root tail installs one context, as the generated paired tail");
    check(probe_transfer_token(true, false, 0) == 1 &&
          probe_transfer_token(false, false, 0) == 1,
          "unpaired HLE root tail installs one context, as the generated tail");
    check(probe_transfer_token(true, true, 1) == 1 &&
          probe_transfer_token(false, true, 1) == 1,
          "paired HLE native continuation installs one context, as the generated call");
}

/* Physical footer of a token probe: consumes its completion context once and
 * returns natively, installing nothing (the generated body's own RTS). */
enum { kTokenFooter = 0x009f00 };
static uint64 token_footer_seen;
static unsigned token_footer_calls;
static RecompReturn token_probe_footer(CpuState *cpu) {
    uint16 entry = cpu->S;
    uint8 hrv = cpu->host_return_valid;
    token_footer_seen = sr_tailcall_context_token();
    ++token_footer_calls;
    check(cpu_take_tailcall_entry_context(cpu, &entry, &hrv) == 1,
          "token footer consumes its completion context");
    return RECOMP_RETURN_NORMAL;
}

/* The token the next generated paired transfer sees after one body returns,
 * as installs since the baseline. HLE: ReturnActivation's physical-footer
 * request, then its wrapper's finish runs the footer. Generated: the body's
 * plain RTS, which installs no context. */
static uint64 probe_footer_next_token(bool hle, uint8 hrv) {
    CpuState cpu = {0};
    cpu.S = 0x1fe0u;
    RecompStackPush("footer-host-caller");
    const uint64 base = token_probe_baseline();
    const unsigned footers = token_footer_calls;
    token_footer_seen = 0;
    if (hle) {
        RecompStackPush("footer-hle-wrapper");
        g_cpu_entry_s[g_recomp_stack_top - 1] = cpu.S;
        g_cpu_entry_hrv[g_recomp_stack_top - 1] = hrv;
        check(cpu_hle_physical_footer_request(&cpu, kTokenFooter, token_probe_footer,
                                              0x008000u), "token footer request queued");
        const uint64 requested = sr_tailcall_context_token();
        RecompStackPop();
        check(cpu_finish_hle_return(&cpu, RECOMP_RETURN_TAILCALL, cpu.S, hrv) ==
                  RECOMP_RETURN_NORMAL &&
              token_footer_calls == footers + 1u && token_footer_seen == requested &&
              requested != 0 && sr_tailcall_context_token() == 0,
              "HLE physical footer runs once under the request's own serial");
    }
    token_probe_seen = 0;
    token_probe_entry = 0;
    token_probe_hrv = 0xff;
    check(cpu_dispatch_paired_tail_from(&cpu, kTokenProbe, cpu.S, 1, 0x008000u) ==
              RECOMP_RETURN_NORMAL && token_probe_entry == 0x1fe0u && token_probe_hrv == 1 &&
              g_recomp_stack_top == 1 && !cpu_take_tailcall_return_context(NULL, NULL),
          "next paired transfer after the footer completes once");
    RecompStackPop();
    return token_probe_seen ? token_probe_seen - base : 0;
}

static void test_hle_footer_single_install(void) {
    for (uint8 hrv = 0; hrv <= 1; ++hrv) {
        check(probe_footer_next_token(true, hrv) == 1 &&
              probe_footer_next_token(false, hrv) == 1,
              "HLE physical footer advances no serial, as the generated RTS");
    }
}

/* The request's serial survives only while the slot still holds the
 * request's own install; a context installed in between is never adopted. */
static void test_hle_tail_serial_guard(void) {
    CpuState cpu = {0};
    cpu.S = 0x1fe0u;
    for (unsigned footer = 0; footer <= 1; ++footer) {
        RecompStackPush("guard-host-caller");
        RecompStackPush("guard-hle-wrapper");
        g_cpu_entry_s[g_recomp_stack_top - 1] = cpu.S;
        g_cpu_entry_hrv[g_recomp_stack_top - 1] = 1;
        check(footer ? cpu_hle_physical_footer_request(&cpu, kTokenFooter, token_probe_footer,
                                                       0x008000u)
                     : cpu_hle_tailcall_request(kTokenProbe, 0x008000u),
              "guard HLE request queued");
        const uint64 requested = sr_tailcall_context_token();
        if (footer) {
            sr_inherit_physical_footer_context(cpu.S, 1, 1, 0);
            sr_set_native_continuation_leaf(kTokenFooter, token_probe_footer);
        } else {
            cpu_tailcall_inherit_return_context(cpu.S, 1);
        }
        const uint64 replaced = sr_tailcall_context_token();
        RecompStackPop();
        token_probe_seen = token_footer_seen = 0;
        check(cpu_finish_hle_return(&cpu, RECOMP_RETURN_TAILCALL, cpu.S, 1) ==
                  RECOMP_RETURN_NORMAL && sr_tailcall_context_token() == 0,
              "guard transfer completes");
        const uint64 seen = footer ? token_footer_seen : token_probe_seen;
        check(requested != 0 && replaced != 0 && replaced != requested &&
              seen != 0 && seen != requested && seen != replaced,
              footer ? "footer keep-serial guard refuses a different installed context"
                     : "paired keep-serial guard refuses a different installed context");
        RecompStackPop();
    }
}

static void test_paired_tail_adopts_owner_after_dropped_frame(void) {
    CpuState cpu = {0};
    WatchdogFrameStart();
    RecompStackPush("jsl-caller");
    cpu.S = 0x1f00u;
    adopt_owner_entry = cpu.S;
    check(cpu_dispatch_paired_tail_from(&cpu, 0x009400u, adopt_owner_entry, 1u, 0x008000u) == RECOMP_RETURN_NORMAL &&
              adopt_continuations == 1u && cpu.S == (uint16)(adopt_owner_entry + 3u) &&
              g_recomp_stack_top == 1 && tail_dispatch_depth == 0u,
          "a dropped-frame transfer resumes the owner's flat driver exactly once");
    check(cpu_take_tailcall_return_context(NULL, NULL) == 0,
          "an adopted transfer leaves no pending context");
    cpu.S = 0x1f00u;
    adopt_owner_entry = cpu.S;
    check(cpu_dispatch_paired_tail_from(&cpu, 0x009700u, adopt_owner_entry, 1u, 0x008000u) == RECOMP_RETURN_NORMAL &&
              adopt_nested == 1u && g_recomp_stack_top == 1 && tail_dispatch_depth == 0u,
          "partial pulls keep ordinary nested ownership");
    cpu.S = 0x1f00u;
    adopt_owner_entry = cpu.S;
    check(cpu_dispatch_paired_tail_from(&cpu, 0x009800u, adopt_owner_entry, 1u, 0x008000u) == RECOMP_RETURN_NORMAL &&
              adopt_outer_continuations == 1u && cpu.S == (uint16)(adopt_owner_entry + 3u) &&
              g_recomp_stack_top == 1 && tail_dispatch_depth == 0u && g_sr_paired_tail_owner == NULL,
          "a dropped frame behind an inner call envelope resumes the outer owner exactly once");
    check(cpu_take_tailcall_return_context(NULL, NULL) == 0,
          "the outer adoption leaves no pending context");
    RecompStackPop();
}

static void test_native_continuation_driver(void) {
    enum { kChildEntry = 0x1fe0, kLiveBank = 0x80 };
    CpuState cpu = {0};
    for (unsigned prepared = 0; prepared < 2; ++prepared) {
        for (uint8 inherited = 0; inherited < 2; ++inherited) {
            for (uint8 live = 0; live < 2; ++live) {
                WatchdogFrameStart();
                RecompStackPush("prepared-parent");
                cpu.S = kChildEntry;
                cpu.host_return_valid = live;
                cpu.PB = kLiveBank;
                continuation_expected_entry = kChildEntry;
                continuation_expected_hrv = inherited;
                continuation_expected_live = live;
                continuation_expected_bank = kLiveBank;
                continuation_expected_depth = 2;
                const unsigned bodies = continuation_bodies;
                const unsigned outward = continuation_outward_calls;
                RecompReturn result;
                if (prepared) {
                    result = cpu_dispatch_native_continuation_from(&cpu,
                        kContinuationFooter, kChildEntry, inherited, kContinuationSource);
                } else {
                    RecompStackPush("conditional-root");
                    g_cpu_entry_s[1] = kChildEntry;
                    g_cpu_entry_hrv[1] = inherited;
                    check(cpu_hle_native_continuation_request(&cpu,
                        kContinuationFooter, kContinuationSource), "root continuation queued");
                    RecompStackPop();
                    result = cpu_finish_hle_return(&cpu, RECOMP_RETURN_TAILCALL,
                                                  kChildEntry, inherited);
                    if (!inherited) {
                        check(result == RECOMP_RETURN_TAILCALL &&
                              continuation_bodies == bodies && g_recomp_stack_top == 1,
                              "unpaired root retires before its continuation is driven");
                        result = sr_dispatch_once_from(&cpu, g_tailcall_pc24,
                            g_tailcall_miss_s, g_tailcall_src24);
                    }
                }
                check(result == (inherited ? RECOMP_RETURN_NORMAL : RECOMP_RETURN_TAILCALL) &&
                      continuation_bodies == bodies + 1 &&
                      continuation_outward_calls == outward &&
                      cpu.host_return_valid == live && cpu.PB == kLiveBank &&
                      cpu.S == kChildEntry + kShortReturnBytes &&
                      g_recomp_stack_top == 1 && !cpu_take_tailcall_return_context(NULL, NULL),
                      "direct/prepared footer pops once and preserves exact outward control");
                if (!inherited)
                    check(g_tailcall_pc24 == kContinuationOutward,
                          "prepared unpaired footer returns the actual outward request");
                RecompStackPop();
            }
        }
    }
    WatchdogFrameStart();
    RecompStackPush("invalid-root");
    g_cpu_entry_s[0] = kChildEntry;
    g_cpu_entry_hrv[0] = 1;
    for (unsigned result = RECOMP_RETURN_NORMAL; result <= RECOMP_RETURN_OWNED_UNWIND;
         ++result) {
        if (result == RECOMP_RETURN_TAILCALL) continue;
        cpu.host_return_valid = 0;
        check(cpu_hle_native_continuation_request(&cpu,
            kContinuationFooter, kContinuationSource), "interrupted root request queued");
        RecompStackPop();
        check(cpu_finish_hle_return(&cpu, (RecompReturn)result, kChildEntry, 1) ==
              (RecompReturn)result && !cpu_take_tailcall_return_context(NULL, NULL),
              "invalid/interrupted root result discards only its pending request");
        RecompStackPush("invalid-root");
    }
    cpu.S = kChildEntry;
    for (uint8 inherited = 0; inherited < 2; ++inherited) {
        check(cpu_dispatch_native_continuation_from(&cpu, kContinuationNoEntry,
            kChildEntry, inherited, kContinuationSource) == RECOMP_RETURN_NORMAL &&
            !cpu_take_tailcall_return_context(NULL, NULL),
            "no-prologue completion cannot leak a native continuation context");
        check(cpu_dispatch_native_continuation_from(&cpu, kContinuationEscape,
            kChildEntry, inherited, kContinuationSource) == RECOMP_RETURN_TAILCALL,
            "escaping child preserves its outward token");
        uint16 entry = 0;
        uint8 hrv = 1;
        cpu.host_return_valid = 0;
        check(cpu_take_tailcall_entry_context(&cpu, &entry, &hrv) &&
              entry == kChildEntry && hrv == 0 && cpu.host_return_valid == 1,
              "completion cleanup cannot steal an escaping new context");
    }
    cpu.host_return_valid = 0;
    check(cpu_hle_native_continuation_request(&cpu,
        kContinuationFooter, kContinuationSource), "yielding native request queued");
    const uint64 token = sr_tailcall_context_token();
    cpu_yield_execution(native_frame_yield, NULL);
    check(sr_tailcall_context_token() == token,
          "synchronous yield preserves a native continuation context");
    WatchdogFrameStart();
    check(g_recomp_stack_top == 0 && !cpu_take_tailcall_return_context(NULL, NULL),
          "terminal abandonment clears native continuation context and owner");
    RecompStackPush("adopted-native-parent");
    cpu.S = kChildEntry;
    adopt_owner_entry = kChildEntry;
    continuation_adoption = true;
    const unsigned adopted = adopt_continuations;
    check(cpu_dispatch_native_continuation_from(&cpu, 0x009400u, kChildEntry, 1,
        kContinuationSource) == RECOMP_RETURN_NORMAL &&
        adopt_continuations == adopted + 1 && cpu.host_return_valid == 0 &&
        g_recomp_stack_top == 1 && !cpu_take_tailcall_return_context(NULL, NULL),
        "native continuation reuses the established flat driver adoption");
    continuation_adoption = false;
    RecompStackPop();
}

static void test_selected_native_continuation(void) {
    enum { kChildEntry = 0x1fe0, kAuthoredPcMask = 0xffffff };
    CpuState cpu = {0};
    for (unsigned prepared = 0; prepared < 2; ++prepared) {
        for (uint8 inherited = 0; inherited < 2; ++inherited) {
            for (uint8 live = 0; live < 2; ++live) {
                for (uint8 width = 0; width < kSelectedWidths; ++width) {
                    WatchdogFrameStart();
                    RecompStackPush("selected-prepared-parent");
                    cpu.S = kChildEntry;
                    cpu.host_return_valid = live;
                    cpu.PB = kSelectedLiveBank;
                    cpu.m_flag = width >> 1;
                    cpu.x_flag = width & 1u;
                    cpu.P = kSelectedLiteralStatus;
                    continuation_expected_entry = kChildEntry;
                    continuation_expected_hrv = inherited;
                    continuation_expected_live = live;
                    continuation_expected_bank = kSelectedLiveBank;
                    continuation_expected_depth = 2;
                    selected_expected_width = width;
                    const unsigned calls = selected_leaf_calls;
                    const unsigned outward = continuation_outward_calls;
                    RecompReturn result;
                    if (prepared) {
                        result = cpu_dispatch_native_continuation_leaf_from(&cpu,
                            kSelectedContinuationPc, selected_leaf,
                            kChildEntry, inherited, kContinuationSource);
                    } else {
                        RecompStackPush("selected-conditional-root");
                        g_cpu_entry_s[1] = kChildEntry;
                        g_cpu_entry_hrv[1] = inherited;
                        check(cpu_hle_native_continuation_leaf_request(&cpu,
                            kSelectedContinuationPc, selected_leaf, kContinuationSource),
                            "exact native root leaf request queued");
                        RecompStackPop();
                        result = cpu_finish_hle_return(&cpu, RECOMP_RETURN_TAILCALL,
                            kChildEntry, inherited);
                        if (!inherited) {
                            check(result == RECOMP_RETURN_TAILCALL &&
                                  selected_leaf_calls == calls && g_recomp_stack_top == 1,
                                  "unpaired selected root retires before body dispatch");
                            result = sr_dispatch_once_from(&cpu, g_tailcall_pc24,
                                g_tailcall_miss_s, g_tailcall_src24);
                        }
                    }
                    check(result == (inherited ? RECOMP_RETURN_NORMAL :
                          RECOMP_RETURN_TAILCALL) && selected_leaf_calls == calls + 1 &&
                          continuation_outward_calls == outward &&
                          cpu.S == kChildEntry + kShortReturnBytes &&
                          cpu.PB == kSelectedLiveBank && cpu.host_return_valid == live &&
                          g_recomp_stack_top == 1 && sr_tailcall_context_token() == 0,
                          "selected root/prepared footer returns once without outward dispatch");
                    if (!inherited)
                        check(g_tailcall_pc24 == kContinuationOutward,
                              "selected unpaired body preserves real outward target");
                    RecompStackPop();
                }
            }
        }
    }
    WatchdogFrameStart();
    RecompStackPush("selected-invalid-parent");
    cpu.S = kChildEntry;
    cpu.PB = kSelectedLiveBank;
    cpu.host_return_valid = 1;
    cpu.P = kSelectedLiteralStatus;
    cpu.m_flag = 0;
    cpu.x_flag = 0;
    selected_expected_width = 0;
    g_cpu_entry_s[0] = kChildEntry;
    g_cpu_entry_hrv[0] = 1;
    check(cpu_hle_native_continuation_leaf_request(&cpu, kSelectedContinuationPc,
        selected_leaf, kContinuationSource), "valid context before invalid attempts");
    const uint64 token = sr_tailcall_context_token();
    const CpuState before = cpu;
    const uint32 pc_before = g_tailcall_pc24, source_before = g_tailcall_src24;
    const uint16 miss_before = g_tailcall_miss_s;
    check(!cpu_hle_native_continuation_leaf_request(NULL, kSelectedContinuationPc,
              selected_leaf, kContinuationSource) &&
          !cpu_hle_native_continuation_leaf_request(&cpu, kSelectedContinuationPc,
              NULL, kContinuationSource) &&
          cpu_dispatch_native_continuation_leaf_from(NULL, kSelectedContinuationPc,
              selected_leaf, kChildEntry, 1, kContinuationSource) == RECOMP_RETURN_NORMAL &&
          cpu_dispatch_native_continuation_leaf_from(&cpu, kSelectedContinuationPc,
              NULL, kChildEntry, 1, kContinuationSource) == RECOMP_RETURN_NORMAL &&
          memcmp(&cpu, &before, sizeof(cpu)) == 0 && sr_tailcall_context_token() == token &&
          g_tailcall_pc24 == pc_before && g_tailcall_src24 == source_before &&
          g_tailcall_miss_s == miss_before && g_recomp_stack_top == 1,
          "invalid root/prepared arguments leave CPU/context/dispatch untouched");
    check(sr_take_native_continuation_leaf(kSelectedContinuationPc) == selected_leaf &&
          sr_tailcall_context_token() == token &&
          sr_take_native_continuation_leaf(kSelectedContinuationPc) == NULL,
          "selector consumed once without prematurely consuming return ownership");
    sr_discard_tailcall_context(token);
    check(cpu_hle_native_continuation_leaf_request(&cpu, kSelectedContinuationPc,
        selected_leaf, kContinuationSource), "mirror mismatch request queued");
    check(sr_take_native_continuation_leaf(kSelectedMirrorPc) == NULL &&
          sr_take_native_continuation_leaf(kSelectedContinuationPc) == NULL &&
          sr_tailcall_context_token() != 0,
          "mirrored first PC clears only leaf and preserves ownership context");
    (void)cpu_take_tailcall_return_context(NULL, NULL);
    check(cpu_hle_native_continuation_leaf_request(&cpu,
        kSelectedContinuationPc | ~kAuthoredPcMask, selected_leaf, kContinuationSource),
        "authored PC normalizes consistently with ordinary dispatch");
    check(sr_take_native_continuation_leaf(kSelectedContinuationPc) == selected_leaf,
          "upper non-address bits do not prevent exact 24-bit selection");
    (void)cpu_take_tailcall_return_context(NULL, NULL);
    for (uint8 inherited = 0; inherited < 2; ++inherited) {
        check(cpu_dispatch_native_continuation_leaf_from(&cpu, kSelectedContinuationPc,
            selected_without_prologue, kChildEntry, inherited, kContinuationSource) ==
            RECOMP_RETURN_NORMAL && sr_tailcall_context_token() == 0,
            "selected no-prologue body does not leak entry context");
        const unsigned calls = selected_leaf_calls;
        check(cpu_dispatch_native_continuation_leaf_from(&cpu, kSelectedContinuationPc,
            selected_escape, kChildEntry, inherited, kContinuationSource) ==
            RECOMP_RETURN_TAILCALL && selected_leaf_calls == calls + 1 &&
            sr_take_native_continuation_leaf(kContinuationOutward) == selected_without_prologue,
            "generation cleanup preserves escaped child's new selector");
        (void)cpu_take_tailcall_return_context(NULL, NULL);
    }
    RecompStackPush("selected-owned-root");
    g_cpu_entry_s[1] = kChildEntry;
    g_cpu_entry_hrv[1] = 1;
    const unsigned owned_calls = selected_leaf_calls;
    check(cpu_hle_native_continuation_leaf_request(&cpu, kSelectedContinuationPc,
        selected_leaf, kContinuationSource), "selected owned request queued");
    check(cpu_finish_hle_return(&cpu, RECOMP_RETURN_TAILCALL, kChildEntry, 1) ==
          RECOMP_RETURN_TAILCALL && selected_leaf_calls == owned_calls &&
          sr_tailcall_context_token() != 0,
          "different activation cannot consume a selected owned request");
    RecompStackPop();
    check(cpu_finish_hle_return(&cpu, RECOMP_RETURN_OWNED_UNWIND, kChildEntry, 1) ==
          RECOMP_RETURN_OWNED_UNWIND && selected_leaf_calls == owned_calls &&
          sr_tailcall_context_token() == 0 &&
          sr_take_native_continuation_leaf(kSelectedContinuationPc) == NULL,
          "aborted selected root clears selector without running its body");
    const RecompReturn interrupted[] = {RECOMP_RETURN_SKIP_1, RECOMP_RETURN_SKIP_3,
        RECOMP_RETURN_PARKED_WAIT, RECOMP_RETURN_OWNED_UNWIND};
    for (unsigned i = 0; i < sizeof(interrupted) / sizeof(*interrupted); ++i) {
        cpu.S = kChildEntry;
        continuation_expected_hrv = 1;
        continuation_expected_live = cpu.host_return_valid;
        selected_result = interrupted[i];
        check(cpu_dispatch_native_continuation_leaf_from(&cpu, kSelectedContinuationPc,
            selected_leaf, kChildEntry, 1, kContinuationSource) == interrupted[i] &&
            cpu.S == kChildEntry && sr_tailcall_context_token() == 0,
            "selected interrupted body preserves raw native control without cleanup");
    }
    selected_result = RECOMP_RETURN_NORMAL;
    check(cpu_hle_native_continuation_leaf_request(&cpu, kSelectedContinuationPc,
        selected_leaf, kContinuationSource), "selected request before synchronous yield");
    const uint64 yield_token = sr_tailcall_context_token();
    cpu_yield_execution(native_frame_yield, NULL);
    check(sr_tailcall_context_token() == yield_token,
          "synchronous yield retains the selected continuation");
    WatchdogFrameStart();
    check(sr_tailcall_context_token() == 0 &&
          sr_take_native_continuation_leaf(kSelectedContinuationPc) == NULL &&
          !cpu_hle_native_continuation_leaf_request(&cpu, kSelectedContinuationPc,
              selected_leaf, kContinuationSource),
          "terminal context reset clears selection and absent root rejects unchanged");
    for (unsigned deep = 0; deep < 2; ++deep) {
        WatchdogFrameStart();
        RecompStackPush("selected-adoption-parent");
        cpu.S = kChildEntry;
        cpu.P = kSelectedLiteralStatus;
        cpu.m_flag = 0;
        cpu.x_flag = 0;
        adopt_owner_entry = kChildEntry;
        continuation_expected_entry = kChildEntry;
        continuation_expected_hrv = 1;
        continuation_expected_live = 0;
        continuation_expected_bank = kSelectedLiveBank;
        continuation_expected_depth = 2;
        selected_expected_width = 0;
        selected_frame_bytes = 3;
        selected_leaf_adoption = !deep;
        selected_deep_adoption = deep != 0;
        const unsigned calls = selected_leaf_calls;
        check(cpu_dispatch_paired_tail_from(&cpu, deep ? 0x009800u : 0x009400u,
            kChildEntry, 1, kContinuationSource) == RECOMP_RETURN_NORMAL &&
            selected_leaf_calls == calls + 1 && cpu.S == kChildEntry + 3u &&
            cpu.PB == kSelectedLiveBank && cpu.host_return_valid == 0 &&
            g_recomp_stack_top == 1 && g_sr_paired_tail_owner == NULL &&
            sr_tailcall_context_token() == 0,
            "surviving owner receives selected leaf once across dropped/dead frames");
        selected_leaf_adoption = false;
        selected_deep_adoption = false;
        selected_frame_bytes = kShortReturnBytes;
        RecompStackPop();
    }
}

/* ABI rows independently configure inherited/live HRV, including an unpaired
 * host entry with a real machine frame. They do not claim Northwall ancestry. */
static uint16 raw_footer_entry;
static uint8 raw_footer_hrv, raw_footer_live, raw_footer_pb;
static bool raw_footer_long;
static unsigned raw_footer_calls;
static RecompReturn raw_physical_footer(CpuState *cpu) {
    uint16 entry = cpu->S;
    uint8 hrv = cpu->host_return_valid;
    check(cpu->host_return_valid == raw_footer_live && cpu->PB == raw_footer_pb &&
          cpu->P == 0xf5 && cpu->m_flag == 1 && cpu->x_flag == 0,
          "PF_RAW_TRANSPORT: independent live transport before prologue");
    /* An entry observer may change live transport before context consumption. */
    cpu->host_return_valid ^= 1u;
    RecompStackPush("physical-raw-footer");
    check(cpu_take_tailcall_entry_context(cpu, &entry, &hrv) &&
          entry == raw_footer_entry && hrv == raw_footer_hrv &&
          cpu->host_return_valid == (raw_footer_live ^ 1u) &&
          g_recomp_stack_top == 2 && g_cpu_return_scope != NULL,
          "PF_RAW_OWNERSHIP: captured HRV and observer edits remain independent");
    ++raw_footer_calls;
    return sr_return_native(cpu, entry, hrv, kPhysicalFooter, "physical-raw-footer",
                             -1, NULL, raw_footer_long ? SR_RETURN_LONG : 0u);
}

static void test_physical_footer_unpaired(void) {
    for (unsigned row = 0; row < 16; ++row) {
        CpuState cpu = {0};
        CpuReturnScope scope;
        uint8 saved_pb = 0;
        WatchdogFrameStart();
        cpu.S = 0x1efdu;
        cpu.PB = 0x56;
        raw_footer_hrv = row & 1u;
        raw_footer_live = (row >> 1) & 1u;
        raw_footer_long = (row & 4u) != 0;
        const bool root = (row & 8u) != 0;
        RecompStackPush("physical-raw-caller");
        const uint16 before = raw_footer_long
            ? sr_call_enter_long(&cpu, &scope, &saved_pb, 0x34, 0x8122, 0x8123,
                cpu.S, 0, 0, "physical-raw-caller", kPhysicalDriver)
            : sr_call_enter(&cpu, &scope, 0x8122, 0x8123, cpu.S, 0, 0,
                "physical-raw-caller", kPhysicalDriver);
        raw_footer_entry = cpu.S;
        raw_footer_pb = cpu.PB;
        cpu.host_return_valid = raw_footer_live;
        cpu.P = 0xf5;
        cpu.m_flag = 1;
        cpu.x_flag = 0;
        physical_reads = 0;
        physical_recording = true;
        const unsigned calls = raw_footer_calls;
        RecompReturn result;
        if (root) {
            RecompStackPush("physical-raw-wrapper");
            g_cpu_entry_s[g_recomp_stack_top - 1] = raw_footer_entry;
            g_cpu_entry_hrv[g_recomp_stack_top - 1] = raw_footer_hrv;
            check(cpu_hle_physical_footer_request(&cpu, kPhysicalFooter,
                  raw_physical_footer, kPhysicalDriver), "PF_UNPAIRED_ROOT_REQUEST");
            RecompStackPop();
            result = cpu_finish_hle_return(&cpu, RECOMP_RETURN_TAILCALL,
                                           raw_footer_entry, raw_footer_hrv);
            check(cpu_finish_hle_return(&cpu, result, raw_footer_entry, raw_footer_hrv) == result,
                  "PF_ROOT_FINISH_ONCE: same-depth repeat cannot execute another footer");
        } else {
            result = cpu_dispatch_physical_footer_from(&cpu, kPhysicalFooter,
                raw_physical_footer, raw_footer_entry, raw_footer_hrv, kPhysicalDriver);
        }
        physical_recording = false;
        check(raw_footer_calls == calls + 1u && physical_reads == (raw_footer_long ? 3u : 2u) &&
              result == (raw_footer_hrv ? RECOMP_RETURN_NORMAL : RECOMP_RETURN_TAILCALL) &&
              cpu.S == before && cpu.PB == raw_footer_pb &&
              (!raw_footer_hrv ? g_tailcall_pc24 == 0x568123u : true) &&
              sr_tailcall_context_token() == 0 && g_recomp_stack_top == 1,
              "PF_SINGLE_COMPLETION: unpaired physical body returns outward before caller unwinds");
        const int leave = raw_footer_long
            ? sr_call_leave_long(&cpu, &scope, result, before, saved_pb)
            : sr_call_leave(&cpu, &scope, result, before);
        check(leave == (raw_footer_hrv ? -1 : (int)RECOMP_RETURN_TAILCALL) &&
              g_cpu_return_scope == NULL && cpu.S == before && cpu.PB == 0x56,
              "PF_RAW_CALL_LEAVE: existing short/long call semantics unchanged");
        RecompStackPop();
    }
}

static void test_physical_footer_context_lifecycle(void) {
    enum { kPhysicalContextEntry = 0x1fe0 };
    CpuState cpu = {0};
    SrTailcallEntryContext context;
    WatchdogFrameStart();
    cpu.S = kPhysicalContextEntry;
    cpu.PB = kSelectedLiveBank;
    cpu.host_return_valid = 0;
    RecompStackPush("physical-context-wrapper");
    g_cpu_entry_s[0] = kPhysicalContextEntry;
    g_cpu_entry_hrv[0] = 1;
    check(cpu_hle_physical_footer_request(&cpu, kSelectedContinuationPc,
          selected_without_prologue, kContinuationSource), "PF_CONTEXT_REQUEST");
    const uint64 token = sr_tailcall_context_token();
    check(!sr_take_hle_tail_request(2, &context, NULL) && sr_tailcall_context_token() == token,
          "PF_REQUEST_DEPTH: another activation cannot take physical completion");
    check(sr_take_hle_tail_request(1, &context, NULL) && context.physical_footer &&
          context.entry_stack == kPhysicalContextEntry && context.inherited_hrv == 1 &&
          context.live_hrv == 0 && context.live_pb == kSelectedLiveBank &&
          !sr_take_hle_tail_request(1, NULL, NULL) && sr_tailcall_context_token() == token,
          "PF_REQUEST_TAKE_ONCE: mode survives request-depth consumption");
    (void)cpu_take_tailcall_return_context(NULL, NULL);
    check(cpu_hle_physical_footer_request(&cpu, kSelectedContinuationPc,
          selected_without_prologue, kContinuationSource), "PF_ABORT_REQUEST");
    RecompStackPop();
    const unsigned before_abort = selected_leaf_calls;
    check(cpu_finish_hle_return(&cpu, RECOMP_RETURN_OWNED_UNWIND, kPhysicalContextEntry, 1) ==
          RECOMP_RETURN_OWNED_UNWIND && selected_leaf_calls == before_abort &&
          sr_tailcall_context_token() == 0 &&
          sr_take_native_continuation_leaf(kSelectedContinuationPc) == NULL,
          "PF_ABORT_CLEANUP: raw nonnormal result discards only this request");

    RecompStackPush("physical-same-depth-wrapper");
    g_cpu_entry_s[0] = kPhysicalContextEntry;
    g_cpu_entry_hrv[0] = 1;
    check(cpu_hle_physical_footer_request(&cpu, kSelectedContinuationPc,
          selected_without_prologue, kContinuationSource), "PF_REUSE_PHYSICAL_REQUEST");
    const uint64 stale = sr_tailcall_context_token();
    check(cpu_hle_native_continuation_leaf_request(&cpu, kSelectedContinuationPc,
          selected_without_prologue, kContinuationSource), "PF_REUSE_GENERIC_REQUEST");
    sr_discard_tailcall_context(stale);
    check(sr_take_hle_tail_request(1, &context, NULL) && !context.physical_footer &&
          context.native_leaf == selected_without_prologue && sr_tailcall_context_token() != 0,
          "PF_ORDINARY_REUSE: generic replacement clears mode and survives stale token");
    (void)cpu_take_tailcall_return_context(NULL, NULL);
    cpu_tailcall_inherit_return_context(kPhysicalContextEntry, 1);
    check(cpu_hle_tailcall_request(kSelectedContinuationPc, kContinuationSource) &&
          sr_take_hle_tail_request(1, &context, NULL) && !context.physical_footer &&
          !context.preserve_live_transport && context.native_leaf == NULL,
          "PF_ORDINARY_INITIALIZER: ordinary request clears mode/transport/selector");
    (void)cpu_take_tailcall_return_context(NULL, NULL);

    check(cpu_hle_physical_footer_request(&cpu, kSelectedContinuationPc,
          selected_without_prologue, kContinuationSource), "PF_INVALID_CONTROL_REQUEST");
    const uint64 valid = sr_tailcall_context_token();
    check(!cpu_hle_physical_footer_request(NULL, kSelectedContinuationPc,
              selected_without_prologue, kContinuationSource) &&
          !cpu_hle_physical_footer_request(&cpu, kSelectedContinuationPc, NULL,
              kContinuationSource) &&
          cpu_dispatch_physical_footer_from(NULL, kSelectedContinuationPc,
              selected_without_prologue, kPhysicalContextEntry, 1, kContinuationSource) ==
              RECOMP_RETURN_NORMAL &&
          cpu_dispatch_physical_footer_from(&cpu, kSelectedContinuationPc, NULL,
              kPhysicalContextEntry, 1, kContinuationSource) == RECOMP_RETURN_NORMAL &&
          sr_tailcall_context_token() == valid,
          "PF_INVALID_UNCHANGED: invalid physical requests preserve pending context");
    check(sr_take_native_continuation_leaf(kSelectedMirrorPc) == NULL &&
          sr_take_native_continuation_leaf(kSelectedContinuationPc) == NULL,
          "PF_SELECTION_MISMATCH: mirrored first target clears exact selector");
    (void)cpu_take_tailcall_return_context(NULL, NULL);
    check(cpu_hle_physical_footer_request(&cpu, kContinuationNoEntry,
          selected_without_prologue, kContinuationSource), "PF_MISSING_REQUEST");
    check(sr_take_native_continuation_leaf(kSelectedContinuationPc) == NULL,
          "PF_UNRELATED_FIRST: unrelated dispatch clears selection");
    RecompStackPop();
    check(cpu_finish_hle_return(&cpu, RECOMP_RETURN_TAILCALL, kPhysicalContextEntry, 1) ==
          RECOMP_RETURN_NORMAL && sr_tailcall_context_token() == 0,
          "PF_MISSING_CLEANUP: no-prologue registry miss leaves no mode or selector");
    const unsigned no_prologue = selected_leaf_calls;
    check(cpu_dispatch_physical_footer_from(&cpu, kSelectedContinuationPc,
          selected_without_prologue, kPhysicalContextEntry, 1, kContinuationSource) ==
          RECOMP_RETURN_NORMAL && selected_leaf_calls == no_prologue + 1u &&
          sr_tailcall_context_token() == 0,
          "PF_NO_PROLOGUE: unconsumed physical context is cleaned exactly once");
    check(cpu_dispatch_physical_footer_from(&cpu, kSelectedContinuationPc,
          selected_escape, kPhysicalContextEntry, 0, kContinuationSource) == RECOMP_RETURN_TAILCALL &&
          sr_take_native_continuation_leaf(kContinuationOutward) == selected_without_prologue &&
          sr_tailcall_context_token() != 0,
          "PF_REPLACEMENT_CONTEXT: completion cannot erase outward replacement generation");
    (void)cpu_take_tailcall_return_context(NULL, NULL);

    continuation_expected_entry = kPhysicalContextEntry;
    continuation_expected_hrv = 1;
    continuation_expected_live = cpu.host_return_valid;
    continuation_expected_bank = cpu.PB;
    continuation_expected_depth = 1;
    selected_expected_width = 0;
    cpu.P = kSelectedLiteralStatus;
    const RecompReturn raw[] = {RECOMP_RETURN_SKIP_1, RECOMP_RETURN_SKIP_3,
        RECOMP_RETURN_PARKED_WAIT, RECOMP_RETURN_OWNED_UNWIND};
    for (unsigned i = 0; i < sizeof(raw) / sizeof(*raw); ++i) {
        selected_result = raw[i];
        const uint16 stack = cpu.S;
        const uint8 bank = cpu.PB;
        check(cpu_dispatch_physical_footer_from(&cpu, kSelectedContinuationPc,
              selected_leaf, kPhysicalContextEntry, 1, kContinuationSource) == raw[i] &&
              cpu.S == stack && cpu.PB == bank && sr_tailcall_context_token() == 0,
              "PF_RAW_CONTROL: completion preserves nonnormal body control without restoration");
    }
    selected_result = RECOMP_RETURN_NORMAL;
    RecompStackPush("physical-yield-wrapper");
    g_cpu_entry_s[0] = kPhysicalContextEntry;
    g_cpu_entry_hrv[0] = 1;
    check(cpu_hle_physical_footer_request(&cpu, kSelectedContinuationPc,
          selected_without_prologue, kContinuationSource), "PF_YIELD_REQUEST");
    const uint64 yield = sr_tailcall_context_token();
    cpu_yield_execution(native_frame_yield, NULL);
    check(sr_tailcall_context_token() == yield && sr_take_hle_tail_request(1, &context, NULL) &&
          context.physical_footer, "PF_SYNCHRONOUS_YIELD: physical mode remains borrowed");
    WatchdogFrameStart();
    check(sr_tailcall_context_token() == 0 && g_recomp_stack_top == 0 &&
          !cpu_hle_physical_footer_request(&cpu, kSelectedContinuationPc,
              selected_without_prologue, kContinuationSource) &&
          sr_take_native_continuation_leaf(kSelectedContinuationPc) == NULL,
          "PF_ABANDON: terminal reset clears physical request and absent owner rejects");
}

static void test_stacked_result_return(void) {
    CpuState cpu = {0}, other = {0};
    CpuReturnScope outer, inner;
    WatchdogFrameStart();
    cpu.S = 0x1fe0;
    cpu_return_scope_begin(&outer, &cpu, 0x008123u, 0x1fff, 2);
    cpu.S = 0x1fd0; /* the callee's entry S after its JSR frame */
    cpu_return_scope_begin(&inner, &cpu, 0x00a4dfu, 0x1fe0, 2);
    cpu.S = 0x1fce; /* word stashed, one result word pushed, word re-pushed and popped */
    check(cpu_accept_stacked_result_return(&cpu, 0x1fd0, 0x1fcc, 0x00a4dfu, 2) &&
              inner.adjusted_return && !outer.adjusted_return,
          "stacked callee results return to the immediate call and keep native S");
    inner.adjusted_return = 0;
    check(!cpu_accept_stacked_result_return(&cpu, 0x1fd0, 0x1fcc, 0x00a4e0u, 2) &&
              !cpu_accept_stacked_result_return(&cpu, 0x1fd0, 0x1fcc, 0x01a4dfu, 2) &&
              !cpu_accept_stacked_result_return(&cpu, 0x1fd0, 0x1fcb, 0x00a4dfu, 3) &&
              !cpu_accept_stacked_result_return(&cpu, 0x1fd2, 0x1fcc, 0x00a4dfu, 2) &&
              !cpu_accept_stacked_result_return(&other, 0x1fd0, 0x1fcc, 0x00a4dfu, 2) &&
              !cpu_accept_stacked_result_return(&cpu, 0x1fd0, 0x1fcc, 0x008123u, 2),
          "wrong PC, bank, frame kind, activation, CPU or ancestor continuation is not owned");
    check(!cpu_accept_stacked_result_return(&cpu, 0x1fd0, 0x1fcd, 0x00a4dfu, 2),
          "the popped frame must end exactly at native S");
    cpu.S = 0x1fd2;
    check(!cpu_accept_stacked_result_return(&cpu, 0x1fd0, 0x1fd0, 0x00a4dfu, 2),
          "an equal-stack return stays on the host fast path");
    cpu.S = 0x1fda;
    check(!cpu_accept_stacked_result_return(&cpu, 0x1fd0, 0x1fd8, 0x00a4dfu, 2),
          "a callee-clean return belongs to the adjusted-return contract");
    cpu.S = 0x1fce; cpu.emulation = 1;
    check(!cpu_accept_stacked_result_return(&cpu, 0x1fd0, 0x1fcc, 0x00a4dfu, 2),
          "emulation stack wrapping is outside the native contract");
    cpu.emulation = 0; inner.caller_stack_limit = 0x2000;
    check(!cpu_accept_stacked_result_return(&cpu, 0x1fd0, 0x1fcc, 0x00a4dfu, 2),
          "non-WRAM stack window rejected");
    inner.caller_stack_limit = 0x1fe0;
    inner.entry_stack = 0xffff;
    check(!cpu_accept_stacked_result_return(&cpu, 0xffff, 0x1fcc, 0x00a4dfu, 2),
          "an originally wrapping frame cannot become owned after moving S into WRAM");
    inner.entry_stack = 0x1ffe;
    check(!cpu_accept_stacked_result_return(&cpu, 0x1ffe, 0x1fcc, 0x00a4dfu, 2),
          "the original call frame must lie entirely in WRAM too");
    inner.entry_stack = 0x1fd0;
    check(!inner.adjusted_return, "rejected returns never claim the scope");
    cpu_return_scope_end(&inner);
    cpu_return_scope_end(&outer);
    check(!g_cpu_return_scope && !cpu_accept_stacked_result_return(&cpu, 0x1fd0, 0x1fcc, 0x00a4dfu, 2),
          "an unpaired return cannot acquire an owner");
}

static void test_abandoned_continuation_cleanup(void) {
    CpuState cpu = {0};
    CpuReturnScope outer, inner;
    /* An opaque sentinel is never dereferenced. It models a driver whose C
     * activation was abandoned by a terminal/reset boundary. */
    PairedTailDriver *sentinel = (PairedTailDriver *)(void *)&cpu;
    for (unsigned shutdown = 0; shutdown < 2; ++shutdown) {
        WatchdogFrameStart();
        RecompStackPush("abandoned");
        cpu.S = 0x1ff0;
        cpu_return_scope_begin(&outer, &cpu, 0x008100, 0x1fff, 2u);
        cpu_return_scope_begin(&inner, &cpu, 0x008200, 0x1fff, 2u);
        g_cpu_owned_unwind_scope = &outer;
        g_sr_paired_tail_driver = sentinel;
        g_sr_paired_tail_owner = sentinel;
        g_cpu_entry_s[g_recomp_stack_top - 1] = cpu.S;
        g_cpu_entry_hrv[g_recomp_stack_top - 1] = 1;
        check(cpu_hle_tailcall_request(0x009d00u, 0x008000u), "abandoned HLE branch queued");
        if (shutdown) SnesShutdown();
        else WatchdogFrameStart();
        check(g_recomp_stack_top == 0 && g_sr_paired_tail_driver == NULL &&
                  g_sr_paired_tail_owner == NULL && g_cpu_return_scope == NULL &&
                  g_cpu_owned_unwind_scope == NULL &&
                  !cpu_take_tailcall_return_context(NULL, NULL),
              "fresh execution and shutdown clear all abandoned continuation state");
        cpu_return_scope_end(&inner);
        cpu_return_scope_end(&outer);
        check(g_cpu_return_scope == NULL, "late cleanup cannot resurrect abandoned owners");
    }
}

static void test_call_scope_after_caller_stack_reset(void) {
    CpuState cpu = {0};
    CpuReturnScope call;
    WatchdogFrameStart();
    cpu.S = 0x1ff0;       /* the caller reset S above its stale entry 0x1fe0 */
    cpu.S -= 3u;          /* JSL frame */
    cpu_return_scope_begin(&call, &cpu, 0x0082ffu, 0x1fe0, 3u);
    check(call.caller_stack_limit == 0x1ff0,
          "a caller's actual pre-call stack bounds the call, not its stale entry");
    cpu.S = 0x001fu;      /* callee moves S while it clears RAM */
    cpu.S = 0x1ff0;       /* then restores exactly the caller's stack and JMLs back */
    check(cpu_accept_indirect_return(&cpu, 0x1fed, 0x0082ffu),
          "a stack-reset caller resumes at its own continuation");
    cpu.S = 0x1ff3;
    check(!cpu_accept_indirect_return(&cpu, 0x1fed, 0x0082ffu),
          "a resume above the caller's pre-call stack is still rejected");
    cpu_return_scope_end(&call);
    cpu.S = 0x1fd0;
    cpu_return_scope_begin(&call, &cpu, 0x008123u, 0x1fe0, 2u);
    check(call.caller_stack_limit == 0x1fe0,
          "an ordinary caller keeps its entry stack as the bound");
    cpu_return_scope_end(&call);
}

static void test_return_ownership(void) {
    CpuState cpu = {0}, other = {0};
    CpuReturnScope outer, inner;
    cpu.emulation=0; cpu.S=0x1fe0;
    WatchdogFrameStart();
    cpu_return_scope_begin(&outer,&cpu,0x008123,0x1fff,2);
    cpu.S=0x1fd0;
    cpu_return_scope_begin(&inner,&cpu,0x008123,0x1fe0,2);
    cpu.S=0x1fd2;
    check(cpu_accept_indirect_return(&cpu,0x1fd0,0x008123),
          "exact immediate continuation accepts a manually popped native frame");
    check(!cpu_accept_indirect_return(&cpu,0x1fe0,0x008123) &&
          !cpu_accept_indirect_return(&cpu,0x1fd0,0x018123) &&
          !cpu_accept_indirect_return(&other,0x1fd0,0x008123),
          "indirect continuation never resumes an ancestor, wrong bank or CPU");
    cpu.S=0x1fd3;
    check(!cpu_accept_indirect_return(&cpu,0x1fd0,0x008123),
          "indirect continuation requires the exact post-pop stack");
    cpu.S=0x1fda;
    check(cpu_accept_adjusted_return(&cpu,0x1fd0,0x1fd8,0x008123,2) &&
              inner.adjusted_return && !outer.adjusted_return,
          "relocated frame belongs only to immediate recursive call");
    inner.adjusted_return=0;
    check(!cpu_accept_adjusted_return(&cpu,0x1fd0,0x1fd8,0x008124,2) &&
          !cpu_accept_adjusted_return(&cpu,0x1fd0,0x1fd8,0x018123,2) &&
          !cpu_accept_adjusted_return(&cpu,0x1fd0,0x1fd8,0x008123,3) &&
          !cpu_accept_adjusted_return(&cpu,0x1fe0,0x1fd8,0x008123,2) &&
          !cpu_accept_adjusted_return(&other,0x1fd0,0x1fd8,0x008123,2),
          "wrong PC, bank, frame kind, activation, and CPU are not owned returns");
    cpu.S=0x1fe2;
    check(!cpu_accept_adjusted_return(&cpu,0x1fd0,0x1fe0,0x008123,2),
          "same-PC ancestor return cannot cross caller frame boundary");
    cpu.S=0x1fd2;
    check(!cpu_accept_adjusted_return(&cpu,0x1fd0,0x1fd0,0x008123,2),
          "ordinary equal-stack return is not a callee-clean proof");
    cpu.S=0x1fda; cpu.emulation=1;
    check(!cpu_accept_adjusted_return(&cpu,0x1fd0,0x1fd8,0x008123,2),
          "emulation stack wrapping is outside native contract");
    cpu.emulation=0; inner.caller_stack_limit=0x2000;
    check(!cpu_accept_adjusted_return(&cpu,0x1fd0,0x1fd8,0x008123,2),
          "non-WRAM stack window rejected");
    inner.caller_stack_limit=0x1fe0; cpu.S=0;
    check(!cpu_accept_adjusted_return(&cpu,0x1fd0,0xfffe,0x008123,2),
          "wrapped post-return stack rejected");
    cpu_return_scope_end(&inner);
    check(g_cpu_return_scope==&outer && !inner.adjusted_return,
          "scope pop restores outer owner without claiming rejected returns");
    cpu_return_scope_end(&outer);
    check(!g_cpu_return_scope && !cpu_accept_adjusted_return(&cpu,0x1fd0,0x1fd8,0x008123,2),
          "unpaired return cannot acquire an owner");
    cpu.S=0x1ff0; cpu_return_scope_begin(&outer,&cpu,0x128123,0x1fff,3);
    cpu.S=0x1ff9;
    check(cpu_accept_adjusted_return(&cpu,0x1ff0,0x1ff6,0x128123,3),
          "native long return includes bank and retains six-byte cleanup");
    WatchdogFrameStart(); cpu_return_scope_end(&outer);
    check(!g_cpu_return_scope,"reset does not resurrect an abandoned owner chain");
    cpu.S=0x1ff;
    cpu_reset_scope_begin(&outer,&cpu);
    RecompStackPush("reset-root");
    cpu.S=0x1ff7; /* reset initialized S before pushing arguments and JSR */
    cpu_return_scope_begin(&inner,&cpu,0x008123,0x1ff,2);
    cpu.S=0x1fff;
    check(cpu_accept_adjusted_return(&cpu,0x1ff7,0x1ffd,0x008123,2),
          "explicit reset entry has no stale hardware return-frame boundary");
    cpu_return_scope_end(&inner);
    RecompStackPush("interrupt-during-reset");
    cpu.S=0x1fe0;
    cpu_return_scope_begin(&inner,&cpu,0x008123,0x1fe8,2);
    cpu.S=0x1ff0;
    check(!cpu_accept_adjusted_return(&cpu,0x1fe0,0x1fee,0x008123,2) &&
              inner.caller_stack_limit==0x1fe8,
          "reset scope cannot relax the frame boundary of a nested ISR");
    cpu_return_scope_end(&inner);
    RecompStackPop(); RecompStackPop(); cpu_return_scope_end(&outer);
    check(!g_cpu_return_scope,"explicit reset scope leaves no dangling owner");
}

static void test_return_word_relocation(void) {
    CpuState cpu = {0}, other = {0};
    CpuReturnScope owner, nested;
    CpuReturnScope *word;
    WatchdogFrameStart();
    cpu.S = 0x1ff0;
    cpu_return_scope_begin(&owner, &cpu, 0x008123, 0x1ff5, 2);
    cpu.S = 0x1ff2;
    word = cpu_capture_return_word(&cpu, 0x1ff0, 0x1ff0, 0x8122, 2);
    check(word == &owner, "capture witnesses this call's original word");
    check(!cpu_capture_return_word(&cpu,0x1ff0,0x1ff0,0x8122,1) &&
          !cpu_capture_return_word(&cpu,0x1ff0,0x1ff0,0x8123,2) &&
          !cpu_capture_return_word(&cpu,0x1fee,0x1ff0,0x8122,2) &&
          !cpu_capture_return_word(&other,0x1ff0,0x1ff0,0x8122,2),
          "capture rejects wrong width/value/entry/CPU");
    cpu.PB=1;
    check(!cpu_capture_return_word(&cpu,0x1ff0,0x1ff0,0x8122,2),
          "short return must preserve live PB");
    cpu.PB=0; cpu.S=0x1ff7;
    check(!cpu_capture_return_word(&cpu,0x1ff0,0x1ff5,0x8122,2),
          "same-valued ancestor word is not this call's origin");
    cpu.S=0x1ffc;
    check(!cpu_accept_adjusted_return(&cpu,0x1ff0,0x1ffa,0x008123,2),
          "PC-only rule still protects the caller boundary");
    check(cpu_accept_return_word_relocation(&cpu,0x1ff0,0x1ffa,0x008123,word) &&
          owner.adjusted_return && owner.caller_stack_limit==0x1ff5,
          "witnessed original word preserves exact continuation and native cleanup without rebasing limits");
    owner.adjusted_return=0;
    check(!cpu_accept_return_word_relocation(&cpu,0x1ff0,0x1ffa,0x008123,NULL) &&
          !cpu_accept_return_word_relocation(&cpu,0x1ff0,0x1ffa,0x008124,word) &&
          !cpu_accept_return_word_relocation(&cpu,0x1ff0,0x1ffa,0x018123,word) &&
          !cpu_accept_return_word_relocation(&cpu,0x1fee,0x1ffa,0x008123,word) &&
          !cpu_accept_return_word_relocation(&other,0x1ff0,0x1ffa,0x008123,word),
          "relocation rejects missing/wrong ownership or target");
    cpu.emulation=1;
    check(!cpu_accept_return_word_relocation(&cpu,0x1ff0,0x1ffa,0x008123,word),
          "emulation is not a native word relocation");
    cpu.emulation=0; cpu.S=0;
    check(!cpu_accept_return_word_relocation(&cpu,0x1ff0,0xfffe,0x008123,word),
          "wrapped relocation is rejected");
    cpu.S=0x2000;
    check(!cpu_accept_return_word_relocation(&cpu,0x1ff0,0x1ffe,0x008123,word),
          "relocated frame must remain WRAM");
    cpu.S=0x1fe0; cpu_return_scope_begin(&nested,&cpu,0x008123,0x1ff0,2);
    cpu.S=0x1ffc;
    check(!cpu_accept_return_word_relocation(&cpu,0x1fe0,0x1ffa,0x008123,word),
          "an ancestor witness cannot authorize an inner same-PC return");
    cpu_return_scope_end(&nested);
    cpu.S=0x1ffa;
    check(cpu_return_word_store_disjoint(&cpu,0,0x100,2) &&
          cpu_return_word_store_disjoint(&cpu,0x80,0x100,1) &&
          cpu_return_word_store_disjoint(&cpu,0x7e,0x3000,2) &&
          cpu_return_word_store_disjoint(&cpu,0x7f,0x1ffb,2),
          "ordinary disjoint WRAM writes preserve the pushed word");
    check(!cpu_return_word_store_disjoint(&cpu,0,0x1ffb,1) &&
          !cpu_return_word_store_disjoint(&cpu,0x80,0x1ffc,1) &&
          !cpu_return_word_store_disjoint(&cpu,0x7e,0x1ffa,2) &&
          !cpu_return_word_store_disjoint(&cpu,0,0x420b,1) &&
          !cpu_return_word_store_disjoint(&cpu,0x40,0x100,2) &&
          !cpu_return_word_store_disjoint(&cpu,0,0x1fff,2) &&
          !cpu_return_word_store_disjoint(&cpu,0x7e,0xffff,2),
          "aliasing, hardware, mapper-dependent and wrapping writes invalidate the witness");
    WatchdogFrameStart();
    cpu.S=0x1ffc;
    check(!cpu_accept_return_word_relocation(&cpu,0x1ff0,0x1ffa,0x008123,word),
          "watchdog invalidation cannot resurrect a return-word witness");
    cpu_return_scope_end(&owner);
}

static void test_owned_ancestor_unwind(void) {
    CpuState cpu={0}, other={0};
    CpuReturnScope outer, middle, inner;
    WatchdogFrameStart();
    cpu.S=0x1ffc;
    cpu_return_scope_begin(&outer,&cpu,0x818123,0x1ffb,3);
    cpu.S=0x1ffa;
    cpu_return_scope_begin(&middle,&cpu,0x818123,0x1ffc,2);
    cpu.S=0x1ff8;
    cpu_return_scope_begin(&inner,&cpu,0x008456,0x1ffa,2);
    cpu.S=0x1fff;
    check(!cpu_begin_owned_unwind(&cpu,0x1ffc,0x008123,3) &&
          !cpu_begin_owned_unwind(&cpu,0x1ffc,0x818124,3) &&
          !cpu_begin_owned_unwind(&other,0x1ffc,0x818123,3) &&
          !cpu_begin_owned_unwind(&cpu,0x1ffc,0x818123,2),
          "ancestor needs exact bank, PC, CPU, frame kind and post-pop S");
    cpu.emulation=1;
    check(!cpu_begin_owned_unwind(&cpu,0x1ffc,0x818123,3),"no emulation unwind proof");
    cpu.emulation=0;
    middle.frame_bytes=0;
    check(!cpu_begin_owned_unwind(&cpu,0x1ffc,0x818123,3),"reset ownership is an unwind barrier");
    middle.frame_bytes=2;middle.cpu=&other;
    check(!cpu_begin_owned_unwind(&cpu,0x1ffc,0x818123,3),"foreign owner is an unwind barrier");
    middle.cpu=&cpu;middle.entry_stack=0x1ff7;
    check(!cpu_begin_owned_unwind(&cpu,0x1ffc,0x818123,3),"non-monotone frames are not an unwind proof");
    middle.entry_stack=0x1ffa;cpu.S=0;
    check(!cpu_begin_owned_unwind(&cpu,0xfffd,0x818123,3),"wrapped frame cannot match an active owner");
    cpu.S=0x1fff;
    check(cpu_begin_owned_unwind(&cpu,0x1ffc,0x818123,3) && cpu.PB==0x81 &&
          g_cpu_owned_unwind_scope==&outer && !cpu_finish_owned_unwind(&inner,&cpu),
          "discarded inner frames target exact outer owner, not recursive same-PC middle");
    cpu_return_scope_end(&inner);
    check(!cpu_finish_owned_unwind(&middle,&cpu),"intermediate caller cannot consume token");
    cpu_return_scope_end(&middle);
    check(cpu_finish_owned_unwind(&outer,&cpu) && outer.adjusted_return &&
          !g_cpu_owned_unwind_scope && cpu.S==0x1fff,
          "only exact owner resumes, retaining native post-return S");
    check(!cpu_finish_owned_unwind(&outer,&cpu),"token consumed once");
    cpu_return_scope_end(&outer);

    /* Never search beyond a nearer frame at the same S with a different PC. */
    cpu.S=0x1ffc;cpu_return_scope_begin(&outer,&cpu,0x818123,0x1fff,3);
    cpu_return_scope_begin(&middle,&cpu,0x818456,0x1fff,3);
    cpu.S=0x1ffa;cpu_return_scope_begin(&inner,&cpu,0x008456,0x1ffc,2);
    cpu.S=0x1fff;
    check(!cpu_begin_owned_unwind(&cpu,0x1ffc,0x818123,3),"nearest equal-stack owner is a barrier");
    cpu_return_scope_end(&inner);cpu_return_scope_end(&middle);cpu_return_scope_end(&outer);
    cpu.S=0x1ffc;cpu_return_scope_begin(&outer,&cpu,0x818123,0x1fff,3);
    cpu.S=0x1ffa;cpu_return_scope_begin(&inner,&cpu,0x008456,0x1ffc,2);
    cpu.S=0x1fff;check(cpu_begin_owned_unwind(&cpu,0x1ffc,0x818123,3),"pending terminal unwind");
    WatchdogFrameStart();cpu_return_scope_end(&inner);cpu_return_scope_end(&outer);
    check(!g_cpu_return_scope && !g_cpu_owned_unwind_scope,"reset cannot retain an abandoned token");
}

static void test_reset_tail(void) {
    CpuState cpu={0}, other={0};
    CpuReturnScope root, outer, inner;
    WatchdogFrameStart();cpu.S=0x1ff;
    check(!cpu_begin_reset_tail(&cpu,0x018123,0x028000),"no unframed transfer outside reset execution");
    cpu_reset_scope_begin(&root,&cpu);RecompStackPush("reset");
    cpu.S=0x1fc;cpu_return_scope_begin(&outer,&cpu,0x008012,0x1ff,3);
    RecompStackPush("outer");cpu.S=0x1fa;cpu_return_scope_begin(&inner,&cpu,0x018456,0x1fc,2);
    RecompStackPush("inner");
    check(!cpu_begin_reset_tail(&cpu,0x018123,0x028000),"cannot discard live hardware return frames");
    cpu.S=0x1ff;cpu.emulation=1;
    check(!cpu_begin_reset_tail(&cpu,0x018123,0x028000),"no emulation-mode root transfer");cpu.emulation=0;
    outer.cpu=&other;
    check(!cpu_begin_reset_tail(&cpu,0x018123,0x028000),"foreign owner blocks reset transfer");outer.cpu=&cpu;
    outer.entry_stack=0x1f9;
    check(!cpu_begin_reset_tail(&cpu,0x018123,0x028000),"nonmonotone frame chain blocks reset transfer");outer.entry_stack=0x1fc;
    root.frame_bytes=2;
    check(!cpu_begin_reset_tail(&cpu,0x018123,0x028000),"ordinary caller is not a reset root");root.frame_bytes=0;
    check(!cpu_begin_reset_tail(&cpu,0x1000000,0x028000),"reject non-native target");
    check(cpu_begin_reset_tail(&cpu,0x018123,0x028000) && cpu.PB==1 && cpu.S==0x1ff &&
          g_cpu_owned_unwind_scope==&root,"explicit terminal transfer targets reset owner");
    check(!cpu_begin_reset_tail(&cpu,0x018123,0x028000),"cannot replace pending transfer");
    check(!cpu_finish_reset_tail(&root,&cpu) && !cpu_finish_owned_unwind(&inner,&cpu),"cannot consume before retiring calls");
    RecompStackPop();cpu_return_scope_end(&inner);RecompStackPop();cpu_return_scope_end(&outer);
    check(!cpu_finish_reset_tail(&root,&cpu) && !cpu_finish_owned_unwind(&root,&cpu),"root activation must retire too");
    RecompStackPop();
    check(cpu_finish_reset_tail(&root,&cpu) && !g_cpu_owned_unwind_scope &&
          g_tailcall_pc24==0x018123 && g_tailcall_miss_s==0x1ff && g_tailcall_src24==0x028000,
          "host consumes once, retaining destination and CPU");
    check(!cpu_finish_reset_tail(&root,&cpu),"root transfer consumed once");
    uint16 entry;uint8 hrv;
    check(cpu_take_tailcall_return_context(&entry,&hrv) && entry==0x1ff && !hrv,"new mainline is unpaired");
    cpu_return_scope_end(&root);
    WatchdogFrameStart();cpu_reset_scope_begin(&root,&cpu);RecompStackPush("reset");
    check(cpu_begin_reset_tail(&cpu,0x018123,0x028000),"second root transfer request");
    WatchdogFrameStart();cpu_return_scope_end(&root);
    check(!g_cpu_return_scope && !g_cpu_owned_unwind_scope && !cpu_finish_reset_tail(&root,&cpu),
          "terminal invalidation cannot revive root transfer");
}

#if SNESRECOMP_WATCHDOG
static int watchdog_yields;

static void count_watchdog_yield(void) { ++watchdog_yields; }

/* The verdict depends only on loop headers executed in the frame, so the same
 * program and input trip at the same point on any host. */
static void test_watchdog_budget(void) {
    const uint64_t limit = SNESRECOMP_WATCHDOG_LOOP_HEADER_LIMIT;
    uint64_t index;
    g_watchdog_yield_hook = count_watchdog_yield;
    snes_frame_counter = 0;
    WatchdogFrameStart();
    for (index = 0u; index < 2u * limit; ++index) WatchdogCheck();
    check(!g_watchdog_tripped && watchdog_yields == 0,
          "the boot frame is exempt from the watchdog");
    snes_frame_counter = 7;
    WatchdogFrameStart();
    for (index = 0u; index < limit; ++index) WatchdogCheck();
    check(!g_watchdog_tripped && watchdog_yields == 0,
          "a frame within the loop-header budget runs");
    WatchdogCheck();
    check(g_watchdog_tripped && watchdog_yields == 1,
          "the first loop header past the budget trips the watchdog");
    WatchdogCheck();
    check(watchdog_yields == 1, "a tripped frame yields once");
    WatchdogFrameStart();
    check(!g_watchdog_tripped, "a frame start clears the verdict");
    for (index = 0u; index < limit; ++index) WatchdogCheck();
    WatchdogFrameEnd();
    for (index = 0u; index < limit; ++index) WatchdogCheck();
    check(!g_watchdog_tripped && watchdog_yields == 1,
          "the budget is per frame and stops at the frame boundary");
    check(g_watchdog_loop_headers == 5u * limit + 2u,
          "every loop header is counted");
    g_watchdog_yield_hook = NULL;
    snes_frame_counter = 0;
}
#endif

static RecompReturn indirect_test_leaf(CpuState *cpu) {
    (void)cpu;
    return RECOMP_RETURN_NORMAL;
}

static void test_resolved_indirect_transfer(void) {
    const uint32 target = 0x818100, site = 0x008120;
    CpuState cpu = {0};
    WatchdogFrameStart();
    cpu.S = 0x01f0;
    test_indirect_leaf = indirect_test_leaf;
    for (int change = 0; change < 3; ++change) {
        cpu.x_flag = 0;
        g_sr_runner_event_mask = 0;
        RecompStackPush("indirect");
        check(sr_indirect_tail_transfer(&cpu, cpu.S, target, site) ==
              RECOMP_RETURN_TAILCALL && g_tailcall_pc24 == target &&
              g_tailcall_src24 == site && cpu.PB == 0x81 && g_recomp_stack_top == 0,
              "indirect jump hands off the target and retires its activation");
        if (change == 1) cpu.x_flag = 1;
        if (change == 2) g_sr_runner_event_mask = SR_EVENT_MASK_DYNAMIC_DISPATCH;
#if SNESRECOMP_SEMANTIC_DISPATCH_TRACE
        const bool reused = false;
#else
        const bool reused = change == 0;
#endif
        check(sr_take_dispatch_leaf(&cpu, target) == (reused ? indirect_test_leaf : NULL),
              "registry leaf is reused only while target widths and observation agree");
        check(sr_take_dispatch_leaf(&cpu, target) == NULL &&
              cpu_take_tailcall_return_context(NULL, NULL),
              "registry selection is one shot and independent of ownership");
    }
    g_sr_runner_event_mask = 0;
    test_indirect_leaf = NULL;
    RecompStackPush("missing indirect");
    check(sr_indirect_tail_transfer(&cpu, cpu.S, target, site) ==
          RECOMP_RETURN_NORMAL && g_recomp_stack_top == 0 &&
          !cpu_take_tailcall_return_context(NULL, NULL),
          "missing indirect jump retires the activation without queuing a transfer");
}

int main(void) {
    test_resolved_indirect_transfer();
    test_reset_tail();
    test_owned_ancestor_unwind();
    test_return_word_relocation();
    test_registration_and_initialization();
    test_indirect_pointer();
    test_block_history();
    test_stack_and_tailcalls();
    test_native_continuation_context();
    test_ancestor_skip();
    test_execution_checkpoint();
    test_poll_wait();
    test_outlined_tail_transfer();
    test_paired_tail_driver();
    test_hle_tail_return();
    test_hle_tail_single_install();
    test_hle_footer_single_install();
    test_hle_tail_serial_guard();
    test_paired_tail_adopts_owner_after_dropped_frame();
    test_native_continuation_driver();
    test_selected_native_continuation();
    test_physical_footer_nested();
    test_physical_footer_unpaired();
    test_physical_footer_context_lifecycle();
    test_stacked_result_return();
    test_abandoned_continuation_cleanup();
    test_return_ownership();
    test_call_scope_after_caller_stack_reset();
#if SNESRECOMP_WATCHDOG
    test_watchdog_budget();
#else
    WatchdogFrameStart();
    WatchdogCheck();
    WatchdogFrameEnd();
    check(g_watchdog_loop_headers == 1u && !g_watchdog_tripped,
          "production watchdog accounting");
#endif
    if (failures != 0) return 1;
    puts("runtime CPU infra: PASS");
    return 0;
}
