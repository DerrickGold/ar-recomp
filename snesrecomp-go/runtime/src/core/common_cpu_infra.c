#include "snesrecomp/platform_hooks.h"
#include "snesrecomp/game/bootstrap.h"
#include "snesrecomp/game/generated_support.h"
#include "paired_tail_internal.h"
#include "recomp_hw.h"

#include "snesrecomp/game/runtime.h"
#include "snesrecomp/game/apu_sync.h"
#include "edge_digest.h"
#include "runtime_trace.h"
#include "snesrecomp/game/cpu.h"
#include "snesrecomp/game/trace.h"
#include "support/audio_audit_internal.h"
#include "snes/apu.h"
#include "snes/cart.h"
#include "snes/cpu.h"
#include "snes/dma.h"
#include "snes/dsp.h"
#include "snes/msu1.h"
#include "snes/ppu.h"
#include "snes/saveload.h"
#include "snes/snes.h"
#include "snes/spc.h"
#include "runner_internal.h"
#include "runner_game_module_internal.h"
#include "runner_state_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { kNativeContinuationPcMask = 0xffffff };

Snes *g_snes;
Cpu *g_snes_cpu;
bool g_fail;

SNESRECOMP_HOT_DATA const char *g_last_recomp_func = "(none)";
SNESRECOMP_HOT_BSS const char *g_recomp_stack[kRuntimeRecompStackCapacity];
SNESRECOMP_HOT_BSS int g_recomp_stack_top;
SNESRECOMP_HOT_BSS unsigned long g_recomp_push_count;
SNESRECOMP_HOT_BSS uint16 g_cpu_entry_s[kRuntimeRecompStackCapacity];
SNESRECOMP_HOT_BSS uint8 g_cpu_entry_hrv[kRuntimeRecompStackCapacity];

SNESRECOMP_HOT_BSS uint32 g_sr_block_ring[kRuntimeBlockTraceRingCapacity];
uint32 g_sr_block_aux[kRuntimeBlockTraceRingCapacity];
uint16 g_sr_block_stack[kRuntimeBlockTraceRingCapacity];
SNESRECOMP_HOT_BSS unsigned g_sr_block_index;
#if !SNESRECOMP_TRACE && SNESRECOMP_BLOCK_TRACE_MODE == SNESRECOMP_BLOCK_TRACE_LATEST
SNESRECOMP_HOT_BSS uint32 g_sr_current_guest_block;
#endif

SNESRECOMP_HOT_BSS uint32 g_tailcall_pc24;
SNESRECOMP_HOT_BSS uint16 g_tailcall_miss_s;
SNESRECOMP_HOT_BSS uint32 g_tailcall_src24;
SNESRECOMP_HOT_BSS static SrTailcallEntryContext g_tailcall_context;
/* The slot's one-shot identity; consumers only compare it for equality. An
 * install the generated code also performs takes the next generated serial.
 * An HLE physical-footer request stands for a native RTS, which installs
 * nothing, so it takes a tagged serial instead: the generated count stays the
 * reference's and every live serial stays unique (neither counter can reach
 * the tag bit in practice, as neither can wrap). */
SNESRECOMP_HOT_BSS static uint64 g_tailcall_context_serial;
SNESRECOMP_HOT_BSS static uint64 g_tailcall_generated_serials;
SNESRECOMP_HOT_BSS static uint64 g_tailcall_footer_serials;
#define SR_HLE_FOOTER_SERIAL_TAG (UINT64_C(1) << 63)
SNESRECOMP_HOT_BSS static bool g_tailcall_context_valid;
SNESRECOMP_HOT_BSS static int g_hle_tail_request_depth;
/* Serial the pending HLE request installed; meaningful only with its depth. */
static uint64 g_hle_tail_request_serial;
SNESRECOMP_HOT_BSS PairedTailDriver *g_sr_paired_tail_driver;
SNESRECOMP_HOT_BSS PairedTailDriver *g_sr_paired_tail_owner;

uint64 g_watchdog_loop_headers;
int g_watchdog_tripped;

_Static_assert(kDspHardwareVoiceCount == 8,
               "audio adapter hardware voice count mismatch");
_Static_assert(kDspHardwareVoiceCount ==
                   RTL_AUDIO_ADAPTER_HARDWARE_VOICE_COUNT,
               "audio adapter hardware voice count mismatch");
_Static_assert(kDspExtendedVoiceCount ==
                   RTL_AUDIO_ADAPTER_EXTENDED_VOICE_COUNT,
               "audio adapter extended voice count mismatch");
_Static_assert(kDspMaximumVoiceCount == RTL_AUDIO_ADAPTER_VOICE_MAX,
               "audio adapter maximum voice count mismatch");
_Static_assert(kDspVoiceBus_Unclassified == RTL_AUDIO_VOICE_BUS_UNCLASSIFIED &&
                   kDspVoiceBus_Music == RTL_AUDIO_VOICE_BUS_MUSIC &&
                   kDspVoiceBus_Sfx == RTL_AUDIO_VOICE_BUS_SFX,
               "audio adapter bus values must match the DSP");

static uint32 audio_voice_count(void) {
    return dsp_extendedVoicesEnabled()
        ? kDspMaximumVoiceCount : kDspHardwareVoiceCount;
}

static bool s_audio_extension_enabled;
static RtlGameAudioExtensionSpcOpcodeFilterFunc *s_audio_opcode_filter;
static RtlGameExecutionCheckpointFunc *s_execution_checkpoint;
static RtlGamePollWaitFunc *s_poll_wait;
static bool s_execution_checkpoint_active;
static void install_game_hooks(void);

static bool audio_extension_dsp_operation(
        void *service_context, uint32_t operation, uint32_t voice,
        uint8_t address, uint8_t value, uint8_t update_mask) {
    Apu *apu = (Apu *)service_context;
    const uint32_t voice_count = audio_voice_count();
    if (apu == NULL || apu->dsp == NULL) return false;
    switch ((RtlAudioDspOperation)operation) {
    case RTL_AUDIO_DSP_SET_VOICE_BUS:
        if (voice >= voice_count || value > RTL_AUDIO_VOICE_BUS_SFX)
            return false;
        dsp_setVoiceBus(apu->dsp, (int)voice, (DspVoiceBus)value);
        return true;
    case RTL_AUDIO_DSP_WRITE_VIRTUAL_REGISTER:
        if (voice < kDspHardwareVoiceCount || voice >= voice_count ||
            address >= 0x80u)
            return false;
        dsp_writeVirtualVoiceRegister(
            apu->dsp, (int)voice, address, value);
        return true;
    case RTL_AUDIO_DSP_WRITE_VIRTUAL_CONTROL:
        if (voice < kDspHardwareVoiceCount || voice >= voice_count ||
            address >= 0x80u || value > 1u)
            return false;
        dsp_writeVirtualVoiceControl(
            apu->dsp, (int)voice, address, value != 0u);
        return true;
    case RTL_AUDIO_DSP_WRITE_HARDWARE_MASK:
        if (address >= 0x80u) return false;
        dsp_writeHardwareVoiceMask(apu->dsp, address, value, update_mask);
        return true;
    default:
        return false;
    }
}

static bool populate_audio_extension_context(
        Apu *apu, RtlAudioExtensionContext *context) {
    uint32_t voice_count;
    if (apu == NULL || context == NULL || apu->spc == NULL ||
        apu->dsp == NULL)
        return false;
    voice_count = audio_voice_count();
    memset(context, 0, sizeof(*context));
    context->struct_size = RTL_AUDIO_EXTENSION_CONTEXT_V2_SIZE;
    context->apu_ram = apu->ram;
    context->apu_ram_byte_size = sizeof(apu->ram);
    context->hardware_voice_count = kDspHardwareVoiceCount;
    context->extended_voice_count =
        voice_count - kDspHardwareVoiceCount;
    context->spc_pc = apu->spc->pc;
    context->spc_x = apu->spc->x;
    context->spc_z = (uint8_t)apu->spc->z;
    context->service_context = apu;
    context->dsp_operation = audio_extension_dsp_operation;
    return true;
}

static bool route_game_audio_extension_dsp_write(
        Apu *apu, uint8_t address, uint8_t *value) {
    RtlAudioExtensionContext context;
    if (!s_audio_extension_enabled || g_rtl_game_audio == NULL ||
        g_rtl_game_audio->extension_dsp_write == NULL ||
        value == NULL || !populate_audio_extension_context(apu, &context))
        return true;
    return g_rtl_game_audio->extension_dsp_write(
        &context, address, value);
}

static void route_game_audio_extension_spc_opcode(
        Spc *spc, uint16_t opcode_pc) {
    RtlAudioExtensionContext context;
    if (!s_audio_extension_enabled || g_rtl_game_audio == NULL ||
        g_rtl_game_audio->extension_spc_opcode == NULL || spc == NULL ||
        (s_audio_opcode_filter != NULL && !s_audio_opcode_filter(opcode_pc)) ||
        !populate_audio_extension_context(spc->apu, &context))
        return;
    g_rtl_game_audio->extension_spc_opcode(&context, opcode_pc);
    if (context.struct_size < RTL_AUDIO_EXTENSION_CONTEXT_V2_SIZE ||
        context.flags != 0u || context.spc_z > 1u)
        return;
    spc->pc = context.spc_pc;
    spc->x = context.spc_x;
    spc->z = context.spc_z != 0u;
}

static int route_game_audio_extension_spc_cycle(
        Spc *spc, uint16_t opcode_pc, int cycles) {
    (void)spc;
    if (!s_audio_extension_enabled || g_rtl_game_audio == NULL ||
        g_rtl_game_audio->extension_spc_cycle == NULL)
        return cycles;
    return g_rtl_game_audio->extension_spc_cycle(opcode_pc, cycles);
}

static bool audio_save_transfer(
        void *service_context, uint32_t kind, void *values, uint64_t count) {
    SaveLoadInfo *info = (SaveLoadInfo *)service_context;
    uint64_t index;
    if (info == NULL || info->func == NULL || values == NULL ||
        count > (uint64_t)SIZE_MAX)
        return false;
    switch ((RtlAudioSaveValueKind)kind) {
    case RTL_AUDIO_SAVE_BYTES:
        saveload_bytes(info, values, (size_t)count);
        break;
    case RTL_AUDIO_SAVE_U8:
        saveload_bytes(info, values, (size_t)count);
        break;
    case RTL_AUDIO_SAVE_U16:
        for (index = 0u; index < count; ++index)
            saveload_u16(info, &((uint16_t *)values)[index]);
        break;
    case RTL_AUDIO_SAVE_U32:
        for (index = 0u; index < count; ++index)
            saveload_u32(info, &((uint32_t *)values)[index]);
        break;
    case RTL_AUDIO_SAVE_U64:
        for (index = 0u; index < count; ++index)
            saveload_u64(info, &((uint64_t *)values)[index]);
        break;
    default:
        info->failed = true;
        return false;
    }
    return !info->failed;
}

static void route_game_audio_extension_save(
        Apu *apu, SaveLoadInfo *info) {
    RtlAudioSaveContext context;
    (void)apu;
    if (!s_audio_extension_enabled || g_rtl_game_audio == NULL ||
        g_rtl_game_audio->extension_save == NULL || info == NULL ||
        info->func == NULL)
        return;
    memset(&context, 0, sizeof(context));
    context.struct_size = RTL_AUDIO_SAVE_CONTEXT_V2_SIZE;
    context.saving = (uint8_t)info->saving;
    context.portable = (uint8_t)info->portable;
    context.service_context = info;
    context.transfer = audio_save_transfer;
    g_rtl_game_audio->extension_save(&context);
}

void RtlAudioExtensionConfigure(bool enabled) {
    s_audio_extension_enabled = enabled;
    dsp_setExtendedVoicesEnabled(enabled);
    install_game_hooks();
}

void RtlAudioExtensionNotifyUploadLocked(uint32 source24) {
    RtlAudioExtensionContext context;
    if (!s_audio_extension_enabled || g_rtl_game_audio == NULL ||
        g_rtl_game_audio->extension_upload == NULL || g_snes == NULL ||
        g_snes->apu == NULL)
        return;
    if (populate_audio_extension_context(g_snes->apu, &context))
        g_rtl_game_audio->extension_upload(&context, source24);
}

static bool audio_bus_update_valid(const RtlAudioVoiceBusUpdate *update,
                                   uint32 voice_count) {
    return update != NULL && update->voice < voice_count &&
        update->bus <= RTL_AUDIO_VOICE_BUS_SFX &&
        update->reserved8[0] == 0u && update->reserved8[1] == 0u;
}

static void route_game_audio_dsp_write(Apu *apu, uint8 address, uint8 value) {
    RtlAudioDspWriteContext context;
    RtlAudioDspWriteRouting routing = {
        .struct_size = RTL_AUDIO_DSP_WRITE_ROUTING_V2_SIZE,
    };
    uint32 voice_count;
    uint32 index;
    if (apu == NULL || apu->spc == NULL || apu->dsp == NULL ||
        g_rtl_game_audio == NULL ||
        g_rtl_game_audio->dsp_write_routing == NULL)
        return;
    voice_count = audio_voice_count();
    context.struct_size = RTL_AUDIO_DSP_WRITE_CONTEXT_V2_SIZE;
    context.flags = 0u;
    context.apu_ram = apu->ram;
    context.voice_bus = apu->dsp->voiceBus;
    context.apu_ram_byte_size = sizeof(apu->ram);
    context.voice_bus_count = voice_count;
    context.spc_x = apu->spc->x;
    context.dsp_address = address;
    context.dsp_value = value;
    context.extended_voices_enabled =
        (uint8)(voice_count > kDspHardwareVoiceCount);
    g_rtl_game_audio->dsp_write_routing(&context, &routing);
    if (routing.struct_size < RTL_AUDIO_DSP_WRITE_ROUTING_V2_SIZE ||
        routing.flags != 0u || routing.reserved != 0u ||
        routing.update_count > RTL_AUDIO_DSP_WRITE_UPDATE_MAX)
        return;
    for (index = 0u; index < routing.update_count; ++index) {
        if (!audio_bus_update_valid(&routing.update[index], voice_count))
            return;
    }
    for (index = 0u; index < routing.update_count; ++index) {
        dsp_setVoiceBus(apu->dsp, routing.update[index].voice,
                        (DspVoiceBus)routing.update[index].bus);
    }
}

void rtl_game_audio_state_loaded(Apu *apu) {
    RtlAudioStateLoadedContext context;
    RtlAudioStateLoadedRouting routing = {
        .struct_size = RTL_AUDIO_STATE_LOADED_ROUTING_V2_SIZE,
    };
    uint32 voice_count;
    uint32 index;
    if (apu == NULL || apu->dsp == NULL || g_rtl_game_audio == NULL ||
        g_rtl_game_audio->state_loaded_routing == NULL)
        return;
    voice_count = audio_voice_count();
    context.struct_size = RTL_AUDIO_STATE_LOADED_CONTEXT_V2_SIZE;
    context.flags = 0u;
    context.apu_ram = apu->ram;
    context.apu_ram_byte_size = sizeof(apu->ram);
    context.voice_bus_count = voice_count;
    context.extended_voices_enabled =
        (uint8)(voice_count > kDspHardwareVoiceCount);
    memset(context.reserved8, 0, sizeof(context.reserved8));
    g_rtl_game_audio->state_loaded_routing(&context, &routing);
    if (routing.struct_size < RTL_AUDIO_STATE_LOADED_ROUTING_V2_SIZE ||
        routing.flags != 0u || routing.reserved != 0u ||
        routing.voice_bus_count > voice_count)
        return;
    for (index = 0u; index < routing.voice_bus_count; ++index) {
        if (routing.voice_bus[index] > RTL_AUDIO_VOICE_BUS_SFX) return;
    }
    for (index = 0u; index < routing.voice_bus_count; ++index) {
        dsp_setVoiceBus(apu->dsp, (int)index,
                        (DspVoiceBus)routing.voice_bus[index]);
    }
}

static bool optional_table_matches(uint64_t capabilities, uint64_t bit,
                                   const void *table) {
    return ((capabilities & bit) != 0u) == (table != NULL);
}

static bool game_identity_valid(const RtlGameIdentity *identity) {
    return identity != NULL &&
        identity->struct_size >= RTL_GAME_IDENTITY_V1_SIZE &&
        identity->flags == 0u && identity->game_id != NULL &&
        identity->game_id[0] != '\0';
}

static bool game_execution_valid(const RtlGameExecutionApi *execution) {
    return execution != NULL &&
        execution->struct_size >= RTL_GAME_EXECUTION_API_V2_SIZE &&
        execution->flags == 0u && execution->run_frame != NULL;
}

static bool game_lifecycle_valid(const RtlGameLifecycleApi *lifecycle) {
    return lifecycle != NULL &&
        lifecycle->struct_size >= RTL_GAME_LIFECYCLE_API_V1_SIZE &&
        lifecycle->flags == 0u;
}

static bool game_state_providers_valid(
        const RtlGameStateProviderApi *providers) {
    if (providers == NULL ||
        providers->struct_size < RTL_GAME_STATE_PROVIDER_API_V1_SIZE ||
        providers->flags != 0u ||
        (providers->query_cpu_state == NULL &&
         providers->query_execution_state == NULL))
        return false;
    return providers->query_cpu_state == NULL ||
        providers->cpu_component_handle != NULL;
}

static bool game_audio_valid(const RtlGameAudioApi *audio) {
    const bool spc_upload = audio != NULL &&
        (audio->capabilities & RTL_GAME_AUDIO_CAP_SPC_UPLOAD) != 0u;
    const bool raw_spc_upload = audio != NULL &&
        audio->struct_size >= RTL_GAME_AUDIO_API_V3_SIZE &&
        audio->spc_upload_prepare_raw != NULL;
    const bool voice_routing = audio != NULL &&
        (audio->capabilities & RTL_GAME_AUDIO_CAP_VOICE_ROUTING) != 0u;
    const bool extension = audio != NULL &&
        (audio->capabilities & RTL_GAME_AUDIO_CAP_EXTENSION) != 0u;
    const bool presentation = audio != NULL &&
        (audio->capabilities & RTL_GAME_AUDIO_CAP_PRESENTATION) != 0u;
    if (audio == NULL || audio->struct_size < RTL_GAME_AUDIO_API_V2_SIZE ||
        audio->flags != 0u || audio->capabilities == 0u ||
        (audio->capabilities & ~RTL_GAME_AUDIO_CAP_SUPPORTED) != 0u)
        return false;
    if (spc_upload != (audio->spc_upload_source != NULL) ||
        (!spc_upload &&
         (audio->capabilities & RTL_GAME_AUDIO_CAP_SPC_UPLOAD_TRACKED_WRITES)) ||
        (!spc_upload && (audio->spc_upload_customize != NULL ||
                         audio->spc_upload_commit != NULL ||
                         audio->spc_upload_stack_pop != NULL ||
                         raw_spc_upload)))
        return false;
    if (voice_routing != (audio->dsp_write_routing != NULL) ||
        voice_routing != (audio->state_loaded_routing != NULL))
        return false;
    if (extension != (audio->extension_dsp_write != NULL ||
                      audio->extension_spc_opcode != NULL ||
                      audio->extension_spc_cycle != NULL ||
                      audio->extension_save != NULL ||
                      audio->extension_upload != NULL))
        return false;
    if (audio->struct_size >= RTL_GAME_AUDIO_API_V4_SIZE &&
        audio->extension_spc_opcode_filter != NULL &&
        audio->extension_spc_opcode == NULL)
        return false;
    if (presentation != (audio->apu_port_pace != NULL ||
                         audio->apu_port_write != NULL ||
                         audio->spc_upload_completed != NULL ||
                         audio->mix_output != NULL ||
                         (audio->struct_size >= RTL_GAME_AUDIO_API_V5_SIZE &&
                          audio->apu_port_write_is_handshaked != NULL)))
        return false;
    return true;
}

static SrResult validate_game_module(const RtlGameModule *module) {
    uint64_t capabilities;
    if (module == NULL || module->struct_size < RTL_GAME_MODULE_V2_SIZE)
        return SR_RESULT_INVALID_ARGUMENT;
    if (module->abi_version != RTL_GAME_MODULE_ABI_VERSION)
        return SR_RESULT_UNSUPPORTED;
    capabilities = module->capabilities;
    if ((capabilities & ~RTL_GAME_MODULE_CAP_SUPPORTED) != 0u)
        return SR_RESULT_UNSUPPORTED;
    if ((capabilities & RTL_GAME_MODULE_CAP_REQUIRED) !=
            RTL_GAME_MODULE_CAP_REQUIRED ||
        !optional_table_matches(
            capabilities, RTL_GAME_MODULE_CAP_IDENTITY, module->identity) ||
        !optional_table_matches(
            capabilities, RTL_GAME_MODULE_CAP_EXECUTION,
            module->execution) ||
        !optional_table_matches(
            capabilities, RTL_GAME_MODULE_CAP_LIFECYCLE,
            module->lifecycle) ||
        !optional_table_matches(
            capabilities, RTL_GAME_MODULE_CAP_STATE_PROVIDERS,
            module->state_providers) ||
        !optional_table_matches(
            capabilities, RTL_GAME_MODULE_CAP_AUDIO, module->audio))
        return SR_RESULT_INVALID_ARGUMENT;
    return game_identity_valid(module->identity) &&
        game_execution_valid(module->execution) &&
        (module->lifecycle == NULL ||
         game_lifecycle_valid(module->lifecycle)) &&
        (module->state_providers == NULL ||
         game_state_providers_valid(module->state_providers)) &&
        (module->audio == NULL || game_audio_valid(module->audio))
        ? SR_RESULT_OK : SR_RESULT_INVALID_ARGUMENT;
}

static void install_game_hooks(void) {
    s_audio_opcode_filter = s_audio_extension_enabled &&
        g_rtl_game_audio != NULL &&
        g_rtl_game_audio->struct_size >= RTL_GAME_AUDIO_API_V4_SIZE
        ? g_rtl_game_audio->extension_spc_opcode_filter : NULL;
    s_poll_wait = g_rtl_game_execution != NULL &&
        g_rtl_game_execution->struct_size >= RTL_GAME_EXECUTION_API_V4_SIZE
        ? g_rtl_game_execution->poll_wait : NULL;
    s_execution_checkpoint = g_rtl_game_execution != NULL &&
        g_rtl_game_execution->struct_size >= RTL_GAME_EXECUTION_API_V3_SIZE
        ? g_rtl_game_execution->execution_checkpoint : NULL;
    g_snes_rdnmi_read_hook = g_rtl_game_execution != NULL
        ? g_rtl_game_execution->read_rdnmi : NULL;
    g_apu_spc_dsp_write_hook = g_rtl_game_audio != NULL &&
            g_rtl_game_audio->dsp_write_routing != NULL
        ? route_game_audio_dsp_write : NULL;
    g_apu_spc_dsp_write_filter_hook = s_audio_extension_enabled &&
            g_rtl_game_audio != NULL &&
            g_rtl_game_audio->extension_dsp_write != NULL
        ? route_game_audio_extension_dsp_write : NULL;
    g_spc_opcode_patch_hook = s_audio_extension_enabled &&
            g_rtl_game_audio != NULL &&
            g_rtl_game_audio->extension_spc_opcode != NULL
        ? route_game_audio_extension_spc_opcode : NULL;
    g_spc_opcode_cycle_hook = s_audio_extension_enabled &&
            g_rtl_game_audio != NULL &&
            g_rtl_game_audio->extension_spc_cycle != NULL
        ? route_game_audio_extension_spc_cycle : NULL;
    g_apu_extra_saveload_hook = s_audio_extension_enabled &&
            g_rtl_game_audio != NULL &&
            g_rtl_game_audio->extension_save != NULL
        ? route_game_audio_extension_save : NULL;
}

SrResult RtlRegisterGame(const RtlGameModule *module) {
    SrResult result;
    if (g_snes != NULL) return SR_RESULT_BUSY;
    result = validate_game_module(module);
    if (result != SR_RESULT_OK) return result;
    g_rtl_game_identity = module->identity;
    g_rtl_game_lifecycle = module->lifecycle;
    g_rtl_game_execution = module->execution;
    g_rtl_game_state_providers = module->state_providers;
    g_rtl_game_audio = module->audio;
    s_execution_checkpoint_active = false;
    install_game_hooks();
    msu1_init();
    return SR_RESULT_OK;
}

const char *RtlGameIdentifier(void) {
    return g_rtl_game_identity != NULL ? g_rtl_game_identity->game_id : NULL;
}

_Static_assert(
    RTL_GAME_FRAME_DISPATCH_NMI_IF_ENABLED ==
        SR_GAME_TIMING_DISPATCH_NMI_IF_ENABLED,
    "linked and public game-timing flags must match");
_Static_assert(
    RTL_GAME_FRAME_NMI_ENTERED ==
        SR_GAME_TIMING_TRANSITION_NMI_ENTERED,
    "linked and public game-timing transitions must match");

bool RtlGameDrawPpuFrame(void) {
    if (g_snes != NULL) g_snes->diagnosticDrawRequested = true;
    if (g_rtl_game_execution == NULL ||
        g_rtl_game_execution->draw_ppu_frame == NULL) {
        if (g_snes != NULL && !g_snes->diagnosticMissingDrawReported) {
            g_snes->diagnosticMissingDrawReported = true;
            fprintf(stderr,
                    "[runner] the host requested a PPU frame, but the game "
                    "registered no draw_ppu_frame callback.\n"
                    "[runner] Set RtlGameExecutionApi.draw_ppu_frame, or do "
                    "not request video for an intentional headless run.\n");
        }
        return false;
    }
    g_rtl_game_execution->draw_ppu_frame();
    return true;
}

int RtlGameFrameBegin(void) {
    if (g_snes == NULL) return -1;
    (void)sr_runner_transition_game_timing(
        g_snes, SR_GAME_TIMING_BEGIN_FRAME_SLICE, 0u);
    return 0;
}

int RtlGameFrameComplete(uint32_t flags) {
    if (g_snes == NULL ||
        (flags & ~RTL_GAME_FRAME_DISPATCH_NMI_IF_ENABLED) != 0u)
        return -1;
    return (int)sr_runner_transition_game_timing(
        g_snes, SR_GAME_TIMING_COMPLETE_FRAME_SLICE, flags);
}

uint32_t RtlGamePpuDisplayState(void) {
    const Ppu *ppu = g_snes != NULL ? g_snes->ppu : NULL;
    if (ppu == NULL) return 0u;
    return (uint32_t)ppu->inidisp |
        ((uint32_t)ppu->bgmode << 8) |
        ((uint32_t)ppu->screenEnabled[0] << 16) |
        ((uint32_t)ppu->screenEnabled[1] << 24);
}

SrResult RtlGameApplyPpuFramePolicy(const SrPpuFramePolicy *policy) {
    if (g_snes == NULL) return SR_RESULT_UNAVAILABLE;
    return sr_runner_apply_ppu_frame_policy(g_snes, policy);
}

SrRunnerHandle *RtlGameRunner(void) {
    return g_snes != NULL ? sr_runner_handle(g_snes) : NULL;
}

bool RtlGameEventEnabled(SrEventMask event_mask) {
    return sr_runner_event_enabled(event_mask);
}

void RtlGameEmitInterrupt(SrInterruptKind kind, uint32_t flags,
                          uint32_t pc24, uint16_t vector,
                          int32_t scanline, const char *label) {
    if (g_snes == NULL) return;
    sr_runner_emit_interrupt(g_snes, kind, flags, pc24, vector, scanline,
                             label);
}

uint8 *SnesRomPtr(uint32 address) { return RomPtr(address); }

void SnesEnterNativeMode(void) {
    if (g_snes_cpu == NULL) return;
    g_snes_cpu->e = false;
    g_snes_cpu->sp = 0x01ffu;
    g_snes_cpu->dp = 0u;
    g_snes_cpu->mf = false;
    g_snes_cpu->xf = false;
    g_snes_cpu->d = false;
    g_snes_cpu->i = true;
}

uint8 *IndirPtrDB(uint8 direct_page_address, uint16 offset) {
    uint16 pointer = (uint16)g_ram[direct_page_address] |
                     ((uint16)g_ram[(uint8)(direct_page_address + 1u)] << 8);
    uint32 address = (((uint32)g_snes_cpu->db << 16) | pointer) + offset;
    uint8 bank = (uint8)(address >> 16);
    if (bank == 0x7eu || bank == 0x7fu) {
        return &g_ram[address & kSnesWramMask];
    }
    if ((uint16)address < 0x2000u) return &g_ram[(uint16)address];
    return RomPtr(address & 0xffffffu);
}

void cpu_yield_execution(void (*yield_to_host)(void *), void *context) {
    if (yield_to_host == NULL) return;
    const bool previous = s_execution_checkpoint_active;
    const char *interrupted_name = g_last_recomp_func;
    s_execution_checkpoint_active = true;
    yield_to_host(context);
    s_execution_checkpoint_active = previous;
    g_last_recomp_func = interrupted_name;
}

void cpu_poll_wait(CpuState *cpu, uint32 resume_pc24,
                   uint32 read_address24, uint32 read_width_bytes) {
    uint32 bank, address;
    const char *interrupted_name;
    if (s_poll_wait == NULL || s_execution_checkpoint_active || cpu == NULL ||
        (read_width_bytes != 1u && read_width_bytes != 2u)) return;
    bank = (read_address24 >> 16) & 0xffu;
    address = read_address24 & 0xffffu;
    /* Only reads wholly inside WRAM. No MMIO/ROM/SRAM read, bus probe, or
     * wrapping second byte is introduced by this scheduling seam. */
    if (bank == 0x7eu || bank == 0x7fu) {
        if (address + read_width_bytes > 0x10000u) return;
    } else if (!((bank & 0x7fu) < 0x40u &&
                 address + read_width_bytes <= 0x2000u)) {
        return;
    }
    interrupted_name = g_last_recomp_func;
    s_execution_checkpoint_active = true;
    s_poll_wait(cpu, resume_pc24 & 0xffffffu, read_address24 & 0xffffffu,
                read_width_bytes);
    s_execution_checkpoint_active = false;
    g_last_recomp_func = interrupted_name;
}

bool cpu_poll_apu_port_zero(CpuState *cpu, uint32 resume_pc24, uint16 address) {
#if !SNESRECOMP_BATCH_APU_POLLS || SNESRECOMP_TRACE || SNESRECOMP_WATCHDOG || SNESRECOMP_TRACE_RECORDER
    (void)cpu;
    (void)resume_pc24;
    (void)address;
    return false;
#else
    if (cpu == NULL || !cpu->m_flag || (cpu->DB & 0x7fu) >= 0x40u ||
        address < 0x2140u || address > 0x2143u ||
        s_execution_checkpoint != NULL || s_execution_checkpoint_active ||
        sr_runner_event_enabled(SR_EVENT_MASK_REGISTER_ACCESS |
                                SR_EVENT_MASK_EXECUTION_BLOCK)) return false;

    uint8 status;
    const unsigned polls = rtl_poll_apu_port_zero(address & 3u, &status);
    if (polls == 0u) return false;
    for (unsigned i = 0u; i < polls; ++i) {
        cpu_trace_block(cpu, resume_pc24);
        WatchdogCheck();
    }
    cpu_write_a_m(cpu, status);
    cpu->_flag_Z = status == 0u;
    cpu->_flag_N = status >> 7;
    cpu->P = (uint8)((cpu->P & ~(CPU_P_Z | CPU_P_N)) |
                      (cpu->_flag_Z ? CPU_P_Z : 0u) |
                      (cpu->_flag_N ? CPU_P_N : 0u));
    return status == 0u;
#endif
}

#if defined(SNESRECOMP_PLATFORM_HOOKS) && SNESRECOMP_REMOTE_APU_POLLS
bool cpu_poll_apu_port_x(CpuState *cpu, uint32 resume_pc24, uint16 address, uint8 width) {
#if !SNESRECOMP_TRACE && !SNESRECOMP_WATCHDOG && !SNESRECOMP_TRACE_RECORDER && \
    SNESRECOMP_BLOCK_TRACE_MODE != SNESRECOMP_BLOCK_TRACE_FULL
    if (cpu == NULL || width != 2u - (cpu->x_flag & 1u) ||
        (cpu->DB & 0x7fu) >= 0x40u || address < 0x2140u || address + width > 0x2144u ||
        s_execution_checkpoint_active ||
        sr_runner_event_enabled(SR_EVENT_MASK_REGISTER_ACCESS | SR_EVENT_MASK_EXECUTION_BLOCK))
        return false;

    if (g_sr_apu_packet_wait && g_sr_apu_packet_wait(cpu, resume_pc24, address, width))
        return false;

    const uint16 token = width == 1u ? (uint8)cpu_read_x16(cpu) : cpu_read_x16(cpu);
    uint16 value;
    const unsigned polls = rtl_poll_apu_port_equal(address & 3u, width, token, &value);
    if (!polls) return false;

    for (unsigned i = 0; i < polls; ++i) cpu_trace_block(cpu, resume_pc24);
    const uint16 difference = token - value;
    cpu->_flag_C = token >= value;
    cpu->_flag_Z = token == value;
    cpu->_flag_N = (difference >> (width * 8u - 1u)) & 1u;
    return cpu->_flag_Z;
#else
    (void)cpu;
    (void)resume_pc24;
    (void)address;
    (void)width;
    return false;
#endif
}
#endif

#if SNESRECOMP_TRACE || SNESRECOMP_BLOCK_TRACE_MODE == SNESRECOMP_BLOCK_TRACE_FULL
void cpu_trace_block(CpuState *cpu, uint32 pc24) {
    if (s_execution_checkpoint != NULL && !s_execution_checkpoint_active) {
        const char *interrupted_name = g_last_recomp_func;
        s_execution_checkpoint_active = true;
        s_execution_checkpoint(cpu, pc24 & 0xffffffu);
        s_execution_checkpoint_active = false;
        g_last_recomp_func = interrupted_name;
    }
    unsigned slot = g_sr_block_index++ & kRuntimeBlockTraceRingMask;
    g_sr_block_ring[slot] = pc24 & 0xffffffu;
    g_sr_block_aux[slot] = ((uint32)(cpu->x_flag & 1u) << 17) |
                         ((uint32)(cpu->m_flag & 1u) << 16) | cpu->X;
    g_sr_block_stack[slot] = cpu->S;
    if (sr_runner_event_enabled(SR_EVENT_MASK_EXECUTION_BLOCK)) {
        SrRunnerEvent event = {0};
        event.type = SR_EVENT_EXECUTION_BLOCK;
        event.frame_counter = snes_frame_counter >= 0
            ? (uint64)snes_frame_counter : 0u;
        event.cpu_flags =
            (cpu->m_flag ? SR_CPU_STATE_M_FLAG : 0u) |
            (cpu->x_flag ? SR_CPU_STATE_X_FLAG : 0u) |
            (cpu->emulation ? SR_CPU_STATE_EMULATION : 0u) |
            (cpu->host_return_valid ? SR_CPU_STATE_HOST_RETURN_VALID : 0u);
        event.pc24 = pc24 & 0x00ffffffu;
        event.register_x = cpu->X;
        event.stack_pointer = cpu->S;
        event.label = g_last_recomp_func;
        sr_runner_emit_event(g_snes, SR_EVENT_MASK_EXECUTION_BLOCK, &event);
    }
#if SNESRECOMP_TRACE
    cpu_trace_event(cpu, pc24, CPU_TR_BLOCK, 0u, 0u);
#endif
}
#endif

int sr_block_history_available(void) {
    unsigned available = g_sr_block_index;
    if (available > kRuntimeBlockTraceRingCapacity) {
        available = kRuntimeBlockTraceRingCapacity;
    }
    return (int)available;
}

int sr_block_history(uint32 *output, int maximum) {
    unsigned available;
    int count;
    int index;
    if (output == NULL || maximum <= 0) return 0;
    if (maximum > kRuntimeBlockTraceRingCapacity) {
        maximum = kRuntimeBlockTraceRingCapacity;
    }
    available = (unsigned)sr_block_history_available();
    count = available < (unsigned)maximum ? (int)available : maximum;
    for (index = 0; index < count; ++index) {
        output[index] = g_sr_block_ring[
            (g_sr_block_index - (unsigned)count + (unsigned)index) &
            kRuntimeBlockTraceRingMask];
    }
    return count;
}

static void install_tailcall_context(SrTailcallEntryContext context, bool hle_footer) {
    uint64 *serials = hle_footer ? &g_tailcall_footer_serials : &g_tailcall_generated_serials;
    if (!++*serials) ++*serials;
    g_tailcall_context = context;
    g_tailcall_context_serial = hle_footer ? *serials | SR_HLE_FOOTER_SERIAL_TAG : *serials;
    g_tailcall_context_valid = true;
}

static SrTailcallEntryContext tailcall_context(uint16 entry_stack, uint8 inherited_hrv,
        bool preserve_live_transport, bool physical_footer, uint8 live_hrv, uint8 live_pb) {
    if (!preserve_live_transport && !physical_footer)
        return (SrTailcallEntryContext){
            .entry_stack = entry_stack, .inherited_hrv = inherited_hrv, .live_hrv = inherited_hrv};
    return (SrTailcallEntryContext){
        .entry_stack = entry_stack, .inherited_hrv = inherited_hrv, .live_hrv = live_hrv,
        .live_pb = live_pb, .preserve_live_transport = true, .physical_footer = physical_footer};
}

void cpu_tailcall_inherit_return_context(uint16 entry_stack, uint8 hrv) {
    install_tailcall_context(tailcall_context(entry_stack, hrv, false, false, hrv, 0), false);
}

void sr_inherit_native_continuation_context(uint16 entry_stack, uint8 inherited_hrv,
                                           uint8 live_hrv, uint8 live_pb) {
    install_tailcall_context(
        tailcall_context(entry_stack, inherited_hrv, true, false, live_hrv, live_pb), false);
}

void sr_inherit_physical_footer_context(uint16 entry_stack, uint8 inherited_hrv,
                                       uint8 live_hrv, uint8 live_pb) {
    install_tailcall_context(
        tailcall_context(entry_stack, inherited_hrv, true, true, live_hrv, live_pb), false);
}

void sr_reinstall_hle_tail_context(uint64 request_serial, uint16 entry_stack,
        uint8 inherited_hrv, bool preserve_live_transport, bool physical_footer,
        uint8 live_hrv, uint8 live_pb) {
    const SrTailcallEntryContext context = tailcall_context(entry_stack, inherited_hrv,
        preserve_live_transport, physical_footer, live_hrv, live_pb);
    /* Keep the serial only while the slot still holds the request's own
     * install; any other context in between gets a fresh install, as before. */
    if (request_serial != 0 && g_tailcall_context_valid &&
        g_tailcall_context_serial == request_serial)
        g_tailcall_context = context;
    else
        install_tailcall_context(context, false);
}

void sr_apply_native_continuation_transport(CpuState *cpu) {
    if (cpu != NULL && g_tailcall_context_valid &&
        g_tailcall_context.preserve_live_transport && !g_tailcall_context.transport_applied) {
        cpu->PB = g_tailcall_context.live_pb;
        cpu->host_return_valid = g_tailcall_context.live_hrv;
        g_tailcall_context.transport_applied = true;
    }
}

int cpu_take_tailcall_return_context(uint16 *entry_stack, uint8 *hrv) {
    if (!g_tailcall_context_valid) return 0;
    if (entry_stack != NULL) *entry_stack = g_tailcall_context.entry_stack;
    if (hrv != NULL) *hrv = g_tailcall_context.inherited_hrv;
    g_tailcall_context_valid = false;
    g_hle_tail_request_depth = 0;
    return 1;
}

int cpu_take_tailcall_entry_context(CpuState *cpu, uint16 *entry_stack, uint8 *hrv) {
    if (cpu == NULL || !g_tailcall_context_valid) return 0;
    const bool native = g_tailcall_context.preserve_live_transport;
    const uint8 legacy_hrv = g_tailcall_context.live_hrv;
    sr_apply_native_continuation_transport(cpu);
    (void)cpu_take_tailcall_return_context(entry_stack, hrv);
    /* Native transport was applied before entry probes, or above for direct
     * consumers. Do not overwrite an entry observer's later live mutation. */
    if (!native) cpu->host_return_valid = legacy_hrv;
    return 1;
}

void sr_set_native_continuation_leaf(uint32 pc24, SrNativeContinuationLeaf leaf) {
    if (!g_tailcall_context_valid) return;
    g_tailcall_context.native_leaf_pc = pc24 & kNativeContinuationPcMask;
    g_tailcall_context.native_leaf = leaf;
}

SrNativeContinuationLeaf sr_take_native_continuation_leaf(uint32 pc24) {
    if (!g_tailcall_context_valid || g_tailcall_context.native_leaf == NULL) return NULL;
    const SrNativeContinuationLeaf leaf =
        (pc24 & kNativeContinuationPcMask) == g_tailcall_context.native_leaf_pc
            ? g_tailcall_context.native_leaf : NULL;
    /* Taking the first dispatch clears only selection. The real prologue still
     * consumes independent ownership and retains entry-observer live edits. */
    g_tailcall_context.native_leaf = NULL;
    g_tailcall_context.native_leaf_pc = 0;
    return leaf;
}

uint64 sr_tailcall_context_token(void) {
    return g_tailcall_context_valid ? g_tailcall_context_serial : 0;
}

void sr_discard_tailcall_context(uint64 token) {
    if (token && token == sr_tailcall_context_token())
        (void)cpu_take_tailcall_return_context(NULL, NULL);
}

static inline uint32 function_entry_context(CpuState *cpu, uint16 stack_offset) {
    uint16 entry_s = (uint16)(cpu->S + stack_offset);
    uint8 hrv = cpu->host_return_valid;
    (void)cpu_take_tailcall_entry_context(cpu, &entry_s, &hrv);
    if (g_recomp_stack_top >= 1) {
        g_cpu_entry_s[g_recomp_stack_top - 1] = entry_s;
        g_cpu_entry_hrv[g_recomp_stack_top - 1] = hrv;
    }
    return (uint32)entry_s | ((uint32)hrv << 16);
}

NOINLINE uint32 sr_function_enter(CpuState *cpu, const char *name,
                                  uint32 pc_mx, uint16 stack_offset) {
    uint32 pc = pc_mx & 0xffffffu;
    g_last_recomp_func = name;
    RecompStackPush(name);
    cpu_dbg_funcname(name);
    cpu_trace_func_entry(cpu, pc, name);
    sr_entry_mx_check(cpu, (pc_mx >> 24) & 1u, (pc_mx >> 25) & 1u, name, pc);
    return function_entry_context(cpu, stack_offset);
}

#if SNESRECOMP_COMPACT_SHIPPING
NOINLINE uint32 sr_function_enter_unnamed(CpuState *cpu, uint16 stack_offset) {
    RecompStackPush(NULL);
    return function_entry_context(cpu, stack_offset);
}
#endif

void cpu_tailcall_request(uint32 pc24, uint16 miss_stack,
                          uint32 source_pc24) {
    g_hle_tail_request_depth = 0;
    g_tailcall_pc24 = pc24 & 0xffffffu;
    g_tailcall_miss_s = miss_stack;
    g_tailcall_src24 = source_pc24 & 0xffffffu;
}

/* The request's install is the transfer's own; record its depth and serial. */
static void record_hle_tail_request(uint32 pc24, uint16 entry_stack, uint32 source_pc24) {
    cpu_tailcall_request(pc24, entry_stack, source_pc24);
    g_hle_tail_request_depth = g_recomp_stack_top;
    g_hle_tail_request_serial = g_tailcall_context_serial;
}

int cpu_hle_tailcall_request(uint32 pc24, uint32 source_pc24) {
    if (g_recomp_stack_top <= 0 || g_recomp_stack_top > kRuntimeRecompStackCapacity)
        return 0;
    const unsigned owner = (unsigned)(g_recomp_stack_top - 1);
    const uint16 entry_stack = g_cpu_entry_s[owner];
    cpu_tailcall_inherit_return_context(entry_stack, g_cpu_entry_hrv[owner]);
    record_hle_tail_request(pc24, entry_stack, source_pc24);
    return 1;
}

static int hle_native_request(CpuState *cpu, uint32 pc24,
        RecompReturn (*leaf)(CpuState *cpu), bool physical_footer, uint32 source_pc24) {
    if (cpu == NULL || g_recomp_stack_top <= 0 ||
        g_recomp_stack_top > kRuntimeRecompStackCapacity) return 0;
    const unsigned owner = (unsigned)(g_recomp_stack_top - 1);
    const uint16 entry_stack = g_cpu_entry_s[owner];
    install_tailcall_context(tailcall_context(entry_stack, g_cpu_entry_hrv[owner], true,
        physical_footer, cpu->host_return_valid, cpu->PB), physical_footer);
    if (leaf != NULL) sr_set_native_continuation_leaf(pc24, leaf);
    record_hle_tail_request(pc24, entry_stack, source_pc24);
    return 1;
}

int cpu_hle_native_continuation_request(CpuState *cpu, uint32 pc24,
                                       uint32 source_pc24) {
    return hle_native_request(cpu, pc24, NULL, false, source_pc24);
}

int cpu_hle_native_continuation_leaf_request(CpuState *cpu, uint32 pc24,
        RecompReturn (*leaf)(CpuState *cpu), uint32 source_pc24) {
    return leaf != NULL && hle_native_request(cpu, pc24, leaf, false, source_pc24);
}

/* The generated reference completes this body by a native RTS and installs no
 * context, so the request takes a tagged serial (see g_tailcall_context_serial). */
int cpu_hle_physical_footer_request(CpuState *cpu, uint32 pc24,
        RecompReturn (*footer)(CpuState *cpu), uint32 source_pc24) {
    return footer != NULL && hle_native_request(cpu, pc24, footer, true, source_pc24);
}

int sr_take_hle_tail_request(int activation_depth, SrTailcallEntryContext *context,
                             uint64 *request_serial) {
    if (!g_tailcall_context_valid || !g_hle_tail_request_depth ||
        g_hle_tail_request_depth != activation_depth) return 0;
    g_hle_tail_request_depth = 0;
    if (context != NULL) *context = g_tailcall_context;
    if (request_serial != NULL) *request_serial = g_hle_tail_request_serial;
    return 1;
}

CpuReturnScope *g_cpu_return_scope;
CpuReturnScope *g_cpu_owned_unwind_scope;

/* Invalidate the transient host continuation chain together. Called only
 * when execution is abandoned, never at a synchronous checkpoint/poll yield. */
static void clear_execution_context(void) {
    g_recomp_stack_top = 0;
    g_tailcall_context_valid = false;
    g_hle_tail_request_depth = 0;
    g_sr_paired_tail_driver = NULL;
    g_sr_paired_tail_owner = NULL;
    g_cpu_return_scope = NULL;
    g_cpu_owned_unwind_scope = NULL;
}

int cpu_begin_owned_unwind(CpuState *cpu, uint16 return_stack,
                           uint32 target, uint8 frame_bytes) {
    CpuReturnScope *scope = g_cpu_return_scope;
    if (cpu == NULL || cpu->emulation || g_cpu_owned_unwind_scope != NULL ||
        scope == NULL || scope->cpu != cpu ||
        (frame_bytes != 2u && frame_bytes != 3u) ||
        (uint32)return_stack + frame_bytes != cpu->S || cpu->S > 0x1fffu)
        return 0;
    /* Stop at the nearest frame at this stack position. A matching recursive
     * PC farther up is not evidence. Reset/foreign CPU/non-native owners and
     * a non-monotone scope chain are barriers, not frames to skip past. */
    uint16 previous_stack = scope->entry_stack;
    if (previous_stack >= return_stack) return 0;
    for (; scope != NULL; scope = scope->previous) {
        if (scope->cpu != cpu || (scope->frame_bytes != 2u && scope->frame_bytes != 3u) ||
            scope->entry_stack < previous_stack) return 0;
        previous_stack = scope->entry_stack;
        if (scope->entry_stack < return_stack) continue;
        if (scope->entry_stack != return_stack || scope->frame_bytes != frame_bytes ||
            scope->continuation != (target & 0xffffffu)) return 0;
        g_cpu_owned_unwind_scope = scope;
        cpu->PB = (uint8)(target >> 16);
        return 1;
    }
    return 0;
}

int cpu_finish_owned_unwind(CpuReturnScope *scope, CpuState *cpu) {
    if (scope == NULL || scope != g_cpu_owned_unwind_scope ||
        scope != g_cpu_return_scope || scope->cpu != cpu || !scope->frame_bytes) return 0;
    scope->adjusted_return = 1u;
    g_cpu_owned_unwind_scope = NULL;
    return 1;
}

int cpu_begin_reset_tail(CpuState *cpu, uint32 target, uint32 source) {
    if (!cpu || cpu->emulation || cpu->S > 0x1fffu ||
        g_cpu_owned_unwind_scope || g_recomp_stack_top <= 0 ||
        target > 0xffffffu || source > 0xffffffu) return 0;
    CpuReturnScope *scope = g_cpu_return_scope;
    uint16 previous = 0;
    for (; scope; scope = scope->previous) {
        if (scope->cpu != cpu) return 0;
        if (!scope->frame_bytes) break;
        if ((scope->frame_bytes != 2 && scope->frame_bytes != 3) ||
            scope->entry_stack < previous ||
            (uint32)scope->entry_stack + scope->frame_bytes > cpu->S) return 0;
        previous = scope->entry_stack;
    }
    if (!scope || scope->previous || scope->reset_activation_depth <= 0 ||
        scope->reset_activation_depth > g_recomp_stack_top) return 0;
    /* No continuation can legally return through the discarded native stack.
     * Retire host frames using the existing owned-unwind propagation path. */
    (void)cpu_take_tailcall_return_context(NULL, NULL);
    cpu_tailcall_request(target, cpu->S, source);
    scope->adjusted_return = 1;
    g_cpu_owned_unwind_scope = scope;
    cpu->PB = (uint8)(target >> 16);
    return 1;
}

int cpu_finish_reset_tail(CpuReturnScope *scope, CpuState *cpu) {
    if (!scope || scope != g_cpu_owned_unwind_scope || scope != g_cpu_return_scope ||
        scope->cpu != cpu || scope->frame_bytes || !scope->adjusted_return ||
        scope->previous || g_recomp_stack_top || cpu->S != g_tailcall_miss_s) return 0;
    g_cpu_owned_unwind_scope = NULL;
    scope->adjusted_return = 0;
    scope->reset_activation_depth = 1;
    cpu_tailcall_inherit_return_context(cpu->S, 0);
    cpu->host_return_valid = 0;
    return 1;
}

/* Shared identity contract for moved immediate-call frames. Stack direction
 * and caller bounds remain explicit in the two acceptance rules below. */
static CpuReturnScope *native_return_owner(CpuState *cpu, uint16 entry_stack,
        uint16 return_stack, uint32 target, uint8 frame_bytes) {
    CpuReturnScope *scope = g_cpu_return_scope;
    if (cpu == NULL || scope == NULL || scope->cpu != cpu || cpu->emulation ||
        scope->entry_stack != entry_stack || scope->frame_bytes != frame_bytes ||
        (frame_bytes != 2u && frame_bytes != 3u) ||
        scope->continuation != (target & 0xffffffu) ||
        (uint32)return_stack + frame_bytes != cpu->S ||
        (uint32)entry_stack + frame_bytes > 0x1fffu ||
        cpu->S > 0x1fffu || scope->caller_stack_limit > 0x1fffu)
        return NULL;
    return scope;
}

int cpu_accept_adjusted_return(CpuState *cpu, uint16 entry_stack,
                              uint16 return_stack, uint32 target,
                              uint8 frame_bytes) {
    CpuReturnScope *scope = native_return_owner(cpu, entry_stack, return_stack,
                                               target, frame_bytes);
    /* Only moved native WRAM frames owned by this immediate call. Compare
     * the actual hardware target and frame kind, not stack height alone.
     * The final S cannot cross the suspended caller's own return frame.
     * Unknown/wrapping stacks, unpaired/HLE/ancestor returns stay on their
     * existing paths; there is no scan for a conveniently matching PC. */
    if (scope == NULL || return_stack <= entry_stack ||
        cpu->S > scope->caller_stack_limit)
        return 0;
    scope->adjusted_return = 1u;
    return 1;
}

int cpu_accept_stacked_result_return(CpuState *cpu, uint16 entry_stack,
                                     uint16 return_stack, uint32 target,
                                     uint8 frame_bytes) {
    /* A callee saved its return frame, pushed results, then re-pushed the
     * frame. Only its exact immediate continuation may resume with native S
     * retained for the caller's pulls. Never search ancestors by PC. */
    CpuReturnScope *scope = native_return_owner(cpu, entry_stack, return_stack,
                                               target, frame_bytes);
    if (scope == NULL || return_stack >= entry_stack)
        return 0;
    scope->adjusted_return = 1u;
    return 1;
}

CpuReturnScope *cpu_capture_return_word(CpuState *cpu, uint16 entry_stack,
                                      uint16 source_stack, uint16 word,
                                      uint8 width) {
    CpuReturnScope *scope = g_cpu_return_scope;
    if (scope == NULL || scope->cpu != cpu || cpu->emulation || width != 2u ||
        scope->frame_bytes != 2u || scope->entry_stack != entry_stack ||
        source_stack != entry_stack || (uint32)source_stack + 2u != cpu->S ||
        cpu->S > 0x1fffu ||
        scope->continuation != (((uint32)cpu->PB << 16) |
                               (uint16)(word + 1u)))
        return NULL;
    return scope;
}

int cpu_return_word_store_disjoint(const CpuState *cpu, uint8 bank,
                                   uint16 address, uint8 width) {
    uint32 physical;
    /* Only ordinary WRAM, never a hardware write that could arm a DMA or
     * interrupt with further memory effects. Do not guess a mapper's SRAM. */
    if (cpu->emulation || (width != 1u && width != 2u) ||
        (uint32)address + width > 0x10000u || cpu->S > 0x1ffdu)
        return 0;
    if (bank == 0x7eu || bank == 0x7fu) {
        physical = ((uint32)(bank - 0x7eu) << 16) | address;
    } else if ((bank & 0x40u) == 0u && (uint32)address + width <= 0x2000u) {
        physical = address;
    } else {
        return 0;
    }
    return physical + width <= (uint32)cpu->S + 1u ||
           physical > (uint32)cpu->S + 2u;
}

int cpu_accept_return_word_relocation(CpuState *cpu, uint16 entry_stack,
                                     uint16 return_stack, uint32 target,
                                     const CpuReturnScope *origin) {
    CpuReturnScope *scope = g_cpu_return_scope;
    if (origin == NULL || origin != scope || scope->cpu != cpu ||
        cpu->emulation || scope->frame_bytes != 2u ||
        scope->entry_stack != entry_stack ||
        scope->continuation != (target & 0xffffffu) ||
        return_stack <= entry_stack ||
        (uint32)return_stack + 2u != cpu->S || cpu->S > 0x1fffu)
        return 0;
    /* The native code explicitly moved THIS call's return word, not an
     * ancestor's equal-valued PC. Its actual cleanup can consume a caller
     * frame too; resuming this exact continuation is still what RTS does.
     * Do not extend the PC-only acceptance rule or rebase ancestor limits. */
    scope->adjusted_return = 1u;
    return 1;
}

int cpu_resolve_ancestor_skip(uint16 return_stack) {
    int frame;
    if (g_recomp_stack_top < 2 ||
        g_recomp_stack_top > kRuntimeRecompStackCapacity) return -1;
    /* The emulated stack is authoritative. A hardware RTS may deliberately
     * discard several nested frames, including frames that happened to have
     * paired host callers. Return a SKIP distance to the nearest matching
     * emulated entry instead of resuming an arbitrary lexical C caller. */
    for (frame = g_recomp_stack_top - 2; frame >= 0; --frame) {
        if (g_cpu_entry_s[frame] == return_stack) {
            return (g_recomp_stack_top - 1) - frame;
        }
    }
    return -1;
}

#if !SNESRECOMP_MINIMAL_ACTIVATION_STACK
void RecompStackPush(const char *name) {
    const char *safe_name = name != NULL ? name : "(unnamed)";
    ++g_recomp_push_count;
    if (g_recomp_stack_top < kRuntimeRecompStackCapacity) {
        g_recomp_stack[g_recomp_stack_top++] = safe_name;
    }
    g_last_recomp_func = safe_name;
    boundary_audit_record_entry(safe_name);
}

void RecompStackPop(void) {
    if (g_recomp_stack_top > 0) {
        boundary_audit_record_exit(g_recomp_stack[g_recomp_stack_top - 1]);
        --g_recomp_stack_top;
    }
    g_last_recomp_func = g_recomp_stack_top > 0
        ? g_recomp_stack[g_recomp_stack_top - 1] : "(none)";
}
#endif

void RecompStackDump(void) {
    int frame;
    fprintf(stderr, "Recomp call stack (%d deep):\n", g_recomp_stack_top);
    for (frame = g_recomp_stack_top - 1; frame >= 0; --frame) {
        fprintf(stderr, "  [%d] %s\n", g_recomp_stack_top - 1 - frame,
                g_recomp_stack[frame]);
    }
}

#if SNESRECOMP_WATCHDOG
/* Loop headers one frame may execute before the diagnostic watchdog calls it
 * a stall. Counting the program's own progress instead of host time makes the
 * verdict a property of the program and its input: load, core type, paging
 * cannot trip it for the same generated loop instrumentation. Legitimate
 * long frames, such as an APU upload whose handshakes
 * wait out the port dwell, execute tens of millions. */
#ifndef SNESRECOMP_WATCHDOG_LOOP_HEADER_LIMIT
#define SNESRECOMP_WATCHDOG_LOOP_HEADER_LIMIT (UINT64_C(1) << 28)
#endif

static uint64 g_watchdog_frame_loop_headers;
static bool g_watchdog_enabled;
void (*g_watchdog_yield_hook)(void);

void WatchdogFrameStart(void) {
    g_watchdog_frame_loop_headers = 0u;
    g_watchdog_enabled = true;
    g_watchdog_tripped = 0;
    if (!s_execution_checkpoint_active) clear_execution_context();
}

void WatchdogFrameEnd(void) { g_watchdog_enabled = false; }

void WatchdogCheck(void) {
    ++g_watchdog_loop_headers;
    if (!g_watchdog_enabled ||
        ++g_watchdog_frame_loop_headers <= SNESRECOMP_WATCHDOG_LOOP_HEADER_LIMIT)
        return;
    g_watchdog_enabled = false;
    if (snes_frame_counter == 0) return;
    fprintf(stderr, "watchdog: frame %d exceeded %llu loop headers\n",
            snes_frame_counter,
            (unsigned long long)SNESRECOMP_WATCHDOG_LOOP_HEADER_LIMIT);
    RecompStackDump();
    g_watchdog_tripped = 1;
    if (g_watchdog_yield_hook != NULL) g_watchdog_yield_hook();
}
#else
void WatchdogFrameStart(void) {
    g_watchdog_tripped = 0;
    if (!s_execution_checkpoint_active) clear_execution_context();
}
void WatchdogFrameEnd(void) {}
#if SNESRECOMP_COUNT_WATCHDOG_HEADERS
void WatchdogCheck(void) { ++g_watchdog_loop_headers; }
#endif
#endif

static void clear_published_runner(void) {
    Snes *snes = g_snes;
    const char *apu_audit_prefix = getenv("SNESRECOMP_APU_AUDIT_PREFIX");
    if (snes != NULL && apu_audit_prefix != NULL &&
        apu_audit_prefix[0] != '\0' &&
        !RtlCaptureApuAudit(apu_audit_prefix)) {
        fprintf(stderr,
                "[apu-audit] failed to write capture prefix %s\n",
                apu_audit_prefix);
    }
    if (snes != NULL && g_rtl_game_lifecycle != NULL &&
        g_rtl_game_lifecycle->runner_changed != NULL) {
        g_rtl_game_lifecycle->runner_changed(NULL);
    }
    if (snes != NULL) {
        sr_runner_set_cpu_state_provider(snes, NULL, NULL, NULL);
        sr_runner_set_execution_state_provider(snes, NULL, NULL);
        sr_runner_bind_ppu_services(snes, false);
        sr_trace_bind_runner(snes, 0);
        sr_edge_digest_bind_runner(snes, 0);
    }
    sr_runner_clear_event_subscriptions(snes);
    sr_runner_clear_audio_trace_subscriptions(snes);
    g_snes = NULL;
    g_snes_cpu = NULL;
    g_dma = NULL;
    g_ppu = NULL;
    g_rom = NULL;
    g_sram = NULL;
    g_sram_size = 0;
}

static void publish_runner(Snes *snes) {
    const RtlGameStateProviderApi *providers = g_rtl_game_state_providers;
    const char *apu_audit_prefix = getenv("SNESRECOMP_APU_AUDIT_PREFIX");
    if (snes == NULL) return;
    if (apu_audit_prefix != NULL && apu_audit_prefix[0] != '\0')
        audio_trace_reset();
    sr_runner_bind_ppu_services(snes, true);
    sr_trace_bind_runner(snes, 1);
    sr_edge_digest_bind_runner(snes, 1);
    if (providers != NULL) {
        sr_runner_set_cpu_state_provider(
            snes, providers->query_cpu_state, providers->user_data,
            providers->cpu_component_handle);
        sr_runner_set_execution_state_provider(
            snes, providers->query_execution_state, providers->user_data);
    }
    if (g_rtl_game_lifecycle != NULL &&
        g_rtl_game_lifecycle->runner_changed != NULL)
        g_rtl_game_lifecycle->runner_changed(sr_runner_handle(snes));
}

static bool initialize_game(bool has_rom) {
    RtlGameInitializeContext context;
    if (g_rtl_game_lifecycle == NULL ||
        g_rtl_game_lifecycle->initialize == NULL)
        return true;
    memset(&context, 0, sizeof(context));
    context.struct_size = RTL_GAME_INITIALIZE_CONTEXT_V1_SIZE;
    context.flags = has_rom ? RTL_GAME_INITIALIZE_HAS_ROM : 0u;
    context.runner = sr_runner_handle(g_snes);
    if (has_rom) {
        context.rom_data = g_snes->cart->rom;
        context.rom_byte_size = g_snes->cart->romSize;
    }
    return g_rtl_game_lifecycle->initialize(&context);
}

void SnesShutdown(void) {
    Snes *snes = g_snes;
    clear_published_runner();
    snes_free(snes);
    clear_execution_context(); /* terminal shutdown may abandon C activations */
}

static Snes *initialize_runner(const uint8 *data, int data_size,
                                int paged_mapping, int paged_ram_size) {
    bool loaded;
    if (g_rtl_game_execution == NULL) return NULL;
    SnesShutdown();
    g_snes = snes_init(g_ram);
    if (g_snes == NULL) return NULL;
    publish_runner(g_snes);
    g_snes_cpu = g_snes->cpu;
    g_dma = g_snes->dma;
    g_ppu = g_snes->ppu;
    if (data_size > 0) {
#if SNESRECOMP_ROM_PAGING
        if (data == NULL)
            loaded = cart_load_paged(g_snes->cart, paged_mapping, data_size, paged_ram_size);
        else
#else
        (void)paged_mapping;
        (void)paged_ram_size;
#endif
        loaded = snes_loadRom(g_snes, data, data_size);
        if (!loaded) goto fail;
        g_rom = g_snes->cart->rom;
        if (!initialize_game(true)) goto fail;
        snes_reset(g_snes, true);
        SnesEnterNativeMode();
    } else {
        uint8 *ram = (uint8 *)calloc(2048u, 1u);
        if (ram == NULL) goto fail;
        g_snes->cart->ram = ram;
        g_snes->cart->ramSize = 2048u;
        if (!initialize_game(false)) goto fail;
        ppu_reset(g_ppu);
        dma_reset(g_dma);
    }
    g_sram = g_snes->cart->ram;
    g_sram_size = (int)g_snes->cart->ramSize;
    return g_snes;

fail:
    SnesShutdown();
    return NULL;
}

Snes *SnesInit(const uint8 *data, int data_size) {
    if (data_size < 0 || (data_size > 0 && data == NULL)) return NULL;
    return initialize_runner(data, data_size, 0, 0);
}

#if SNESRECOMP_ROM_PAGING
Snes *SnesInitPaged(int mapping, int rom_size, int ram_size) {
    if (rom_size <= 0) return NULL;
    return initialize_runner(NULL, rom_size, mapping, ram_size);
}
#endif
