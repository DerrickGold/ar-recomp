/* This file defines the general bus functions, so it sees their real names. */
#define SNESRECOMP_FAST_BUS_IMPLEMENTATION 1
#include "snesrecomp/game/cpu.h"

#include "snesrecomp/game/bootstrap.h"
#include "snesrecomp/game/generated_support.h"
#include "snesrecomp/game/runtime.h"
#include "recomp_hw.h"
#include "runner_internal.h"
#include "runner_game_module_internal.h"
#include "runner_state_internal.h"
#include "../snes/snes.h"
#include "../snes/cart.h"
#if defined(SNESRECOMP_FAST_BUS_HIROM_SIZE)
#include "../snes/dsp1.h"
#endif
#include "../snes/cart_map_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "paired_tail_internal.h"

SNESRECOMP_HOT_BSS CpuState g_cpu;
uint32 g_cpu_wait_pc24;
uint32 g_cpu_wait_resume_pc24;
void (*g_cpu_brk_hook)(CpuState *cpu);
void (*g_cpu_cop_hook)(CpuState *cpu);

uint16 sr_cpu_stack_pointer(void) { return g_cpu.S; }
uint8 sr_cpu_program_bank(void) { return g_cpu.PB; }

enum {
    kDispatchDepthCapacity = 256,
    kMissingDispatchCapacity = 256,
};
typedef struct MissingDispatchWarning {
    uint32 site_pc24;
    uint32 target_pc24;
    uint32 hits;
} MissingDispatchWarning;
static uint32 g_dispatch_depth[kDispatchDepthCapacity];
static unsigned g_dispatch_depth_count;
static MissingDispatchWarning
    g_missing_dispatch_warning[kMissingDispatchCapacity];
static unsigned g_missing_dispatch_warning_count;

static int ram_offset(uint8 bank, uint16 address) {
    if (bank == 0x7eu) return address;
    if (bank == 0x7fu) return 0x10000 + address;
    if (address < 0x2000u && (bank <= 0x3fu ||
                              (bank >= 0x80u && bank <= 0xbfu))) {
        return address;
    }
    return -1;
}

static int hardware_register(uint8 bank, uint16 address) {
    return address >= 0x2000u && address < 0x6000u &&
           (bank <= 0x3fu || (bank >= 0x80u && bank <= 0xbfu));
}

static int sram_offset(uint8 bank, uint16 address) {
    uint32 offset;
    if (g_sram == NULL || g_sram_size <= 0) return -1;
    if (g_snes != NULL && g_snes->cart != NULL &&
        g_snes->cart->type == SR_CART_MAPPING_HIROM) {
        const SrCartAddress decoded = sr_cart_map_write_inline(
            SR_CART_MAPPING_HIROM, bank, address, (uint32)g_sram_size);
        return decoded.region == SR_CART_REGION_SRAM ? (int)decoded.offset : -1;
    }
    if (((bank >= 0x70u && bank <= 0x7du) ||
         (bank >= 0xf0u && bank <= 0xfdu)) && address < 0x8000u) {
        offset = ((uint32)(bank & 0x0fu) << 15) | address;
    } else if ((bank <= 0x3fu || (bank >= 0x80u && bank <= 0xbfu)) &&
               address >= 0x6000u && address < 0x8000u) {
        offset = ((uint32)(bank & 0x1fu) << 13) | (address - 0x6000u);
    } else {
        return -1;
    }
    return (int)(offset % (uint32)g_sram_size);
}

/* A cartridge coprocessor's ports sit where a plain board has save RAM. */
static int chip_window(uint8 bank, uint16 address) {
    return address >= 0x6000u && address < 0x8000u && g_snes != NULL &&
           g_snes->cart != NULL && cart_chip_window(g_snes->cart, bank, address);
}

#if defined(SNESRECOMP_FAST_BUS_HIROM_SIZE)
/* Two bytes in the same chip address subrange share one cart decode. The
 * chip still observes both byte transfers in order. */
static inline Cart *chip_word(uint8 bank, uint16 address) {
    if (address < 0x6000u || address >= 0x7fffu || (address & 0xfffu) == 0xfffu)
        return NULL;
    if (!chip_window(bank, address)) return NULL;
    Cart *const cart = g_snes->cart;
    return cart->dsp1 ? cart : NULL;
}
#endif

/* Above $8000, outside the two WRAM banks, both mapped boards hold ROM and nothing
 * else: registers, save RAM and a coprocessor's ports all sit below. Returns the ROM
 * offset of such an address, or -1 for the general path. This is the bulk of a game's
 * table and script reads, so it skips the classification the other regions need. */
static inline int32 rom_half_offset(uint8 bank, uint16 address) {
#if SNESRECOMP_ROM_SHADOW
    (void)bank; (void)address;
    return -1;  /* a shadowed ROM checks every read against its copy */
#else
    const Cart *cart;
    uint32 raw, size;
    if (address < 0x8000u || (uint8)(bank - 0x7eu) <= 1u || g_snes == NULL) return -1;
    cart = g_snes->cart;
    if (cart == NULL || (size = cart->romSize) == 0u) return -1;
    if (cart->type == SR_CART_MAPPING_HIROM) raw = ((uint32)(bank & 0x3fu) << 16) | address;
    else if (cart->type == SR_CART_MAPPING_LOROM) raw = ((uint32)(bank & 0x7fu) << 15) | (address & 0x7fffu);
    else return -1;
    return (int32)sr_cart_wrap_offset(raw, size);
#endif
}

static inline uint8 rom_byte_at(uint32 offset) {
#if SNESRECOMP_ROM_PAGING
    return RtlReadRomByteAt(offset);
#else
    return g_rom[offset];
#endif
}

static void pace_hardware(uint16 address) {
    g_main_cpu_cycles_estimate += RTL_HARDWARE_ACCESS_CYCLE_ESTIMATE;
    if (address >= 0x2140u && address <= 0x217fu) {
        // A port access/poll is a short CPU instruction sequence, not 256
        // CPU cycles. Large catch-up quanta can skip an IPL execute-token
        // acknowledgement before uploaded code replaces the output latch.
        // The frame timeline still owns long-term APU/audio advancement.
        g_apu_pace_cycles_estimate += RTL_APU_PORT_ACCESS_CYCLE_ESTIMATE;
    }
}

uint8 cpu_read8(CpuState *cpu, uint8 bank, uint16 address) {
    int offset = ram_offset(bank, address);
    int save_offset;
    if (offset >= 0) return cpu->ram[offset];
    {
        const int32 rom = rom_half_offset(bank, address);
        if (rom >= 0) return rom_byte_at((uint32)rom);
    }
    if (hardware_register(bank, address)) {
        pace_hardware(address);
        return ReadReg(address);
    }
    if (chip_window(bank, address)) return cart_read(g_snes->cart, bank, address);
    save_offset = sram_offset(bank, address);
    if (save_offset >= 0) return g_sram[save_offset];
#if SNESRECOMP_ROM_SHADOW || SNESRECOMP_ROM_PAGING
    return RomReadByte(((uint32)bank << 16) | address);
#else
    return *RomPtr(((uint32)bank << 16) | address);
#endif
}

uint16 cpu_read16(CpuState *cpu, uint8 bank, uint16 address) {
    int offset = ram_offset(bank, address);
    if (offset >= 0 && offset + 1 < kSnesWramSize) {
        return (uint16)cpu->ram[offset] |
               ((uint16)cpu->ram[offset + 1] << 8);
    }
    if (hardware_register(bank, address) && address != 0xffffu) {
        pace_hardware(address);
        return ReadRegWord(address);
    }
    if (address != 0xffffu) {
        /* Both bytes in the same ROM half; a 64 KiB or larger image keeps them adjacent. */
        const int32 rom = rom_half_offset(bank, address);
        if (rom >= 0 && ((uint32)rom & 0xffffu) != 0xffffu)
            return (uint16)rom_byte_at((uint32)rom) | ((uint16)rom_byte_at((uint32)rom + 1u) << 8);
    }
#if defined(SNESRECOMP_FAST_BUS_HIROM_SIZE)
    Cart *const chip = chip_word(bank, address);
    if (chip != NULL) {
        const bool status = (address & 0x1000u) != 0u;
        const uint8 low = chip->dsp1_ops->read(chip->dsp1, status);
        const uint8 high = chip->dsp1_ops->read(chip->dsp1, status);
        return (uint16)low | ((uint16)high << 8);
    }
#endif
    return (uint16)cpu_read8(cpu, bank, address) |
           ((uint16)cpu_read8(cpu, (uint8)(bank + (address == 0xffffu)),
                              (uint16)(address + 1u)) << 8);
}

#if SNESRECOMP_FAST_BUS
uint16 sr_bus_read16_fallback(CpuState *cpu, uint8 bank, uint16 address) {
#ifdef SNESRECOMP_FAST_BUS_HIROM_SIZE
    if (address >= 0x8000u && address != 0xffffu && (uint8)(bank - 0x7eu) > 1u) {
        const uint8 *at = g_rom + ((((uint32)(bank & 0x3fu) << 16) | address) &
                                   (SNESRECOMP_FAST_BUS_HIROM_SIZE - 1u));
        return (uint16)(at[0] | (at[1] << 8));
    }
#endif
    return cpu_read16(cpu, bank, address);
}

/* Bank zero: low RAM first, then whatever else the address is. */
uint8 sr_bus0_read8(CpuState *cpu, uint16 address) {
    if (address < 0x2000u) return cpu->ram[address];
    return cpu_read8(cpu, 0u, address);
}

uint16 sr_bus0_read16(CpuState *cpu, uint16 address) {
    if (address < 0x1fffu) return (uint16)(cpu->ram[address] | (cpu->ram[address + 1u] << 8));
    return cpu_read16(cpu, 0u, address);
}

uint16 sr_bus0_read16_dp(CpuState *cpu, uint16 address) {
    if (address < 0x1fffu) return (uint16)(cpu->ram[address] | (cpu->ram[address + 1u] << 8));
    return (uint16)cpu_read8(cpu, 0u, address) |
           ((uint16)cpu_read8(cpu, 0u, (uint16)(address + 1u)) << 8);
}

/* The general functions raise the memory-write event, so a watched build stays
 * on them. */
void sr_bus0_write8(CpuState *cpu, uint16 address, uint8 value) {
    if (address < 0x2000u && !sr_runner_event_enabled(SR_EVENT_MASK_MEMORY_WRITE)) {
        cpu->ram[address] = value;
        return;
    }
    cpu_write8(cpu, 0u, address, value);
}

void sr_bus0_write16(CpuState *cpu, uint16 address, uint16 value) {
    if (address < 0x1fffu && !sr_runner_event_enabled(SR_EVENT_MASK_MEMORY_WRITE)) {
        cpu->ram[address] = (uint8)value;
        cpu->ram[address + 1u] = (uint8)(value >> 8);
        return;
    }
    cpu_write16(cpu, 0u, address, value);
}
#endif

uint8 cpu_read8_at(CpuState *cpu, uint8 bank, uint16 address, uint32 read_site_pc24) {
    if (address != 0x4210u || !hardware_register(bank, address))
        return cpu_read8(cpu, bank, address);
    pace_hardware(address);
    return snes_readReg_at(g_snes, address, read_site_pc24);
}

uint16 cpu_read16_at(CpuState *cpu, uint8 bank, uint16 address, uint32 read_site_pc24) {
    if ((address != 0x420fu && address != 0x4210u) || !hardware_register(bank, address))
        return cpu_read16(cpu, bank, address);
    pace_hardware(address);
    const uint8 low = snes_readReg_at(g_snes, address, read_site_pc24);
    const uint8 high = snes_readReg_at(g_snes, (uint16)(address + 1u), read_site_pc24);
    return (uint16)low | ((uint16)high << 8);
}

void cpu_write8(CpuState *cpu, uint8 bank, uint16 address, uint8 value) {
    int offset = ram_offset(bank, address);
    int save_offset;
    if (offset >= 0) {
        if (sr_runner_event_enabled(SR_EVENT_MASK_MEMORY_WRITE)) {
            uint8 old_value = cpu->ram[offset];
            cpu->ram[offset] = value;
            sr_runner_emit_memory_write(
                g_snes, SR_MEMORY_WRAM, (uint32)offset,
                old_value, value, 1u);
        } else {
            cpu->ram[offset] = value;
        }
        return;
    }
    if (hardware_register(bank, address)) {
        pace_hardware(address);
        WriteReg(address, value);
        return;
    }
    if (chip_window(bank, address)) {
        cart_write(g_snes->cart, bank, address, value);
        return;
    }
    save_offset = sram_offset(bank, address);
    if (save_offset >= 0) {
        if (sr_runner_event_enabled(SR_EVENT_MASK_MEMORY_WRITE)) {
            uint8 old_value = g_sram[save_offset];
            g_sram[save_offset] = value;
            sr_runner_emit_memory_write(
                g_snes, SR_MEMORY_SRAM, (uint32)save_offset,
                old_value, value, 1u);
        } else {
            g_sram[save_offset] = value;
        }
    }
}

void cpu_write16(CpuState *cpu, uint8 bank, uint16 address, uint16 value) {
    int offset = ram_offset(bank, address);
    if (offset >= 0 && offset + 1 < kSnesWramSize) {
        if (sr_runner_event_enabled(SR_EVENT_MASK_MEMORY_WRITE)) {
            uint16 old_value = (uint16)cpu->ram[offset] |
                               ((uint16)cpu->ram[offset + 1] << 8);
            cpu->ram[offset] = (uint8)value;
            cpu->ram[offset + 1] = (uint8)(value >> 8);
            sr_runner_emit_memory_write(
                g_snes, SR_MEMORY_WRAM, (uint32)offset,
                old_value, value, 2u);
        } else {
            cpu->ram[offset] = (uint8)value;
            cpu->ram[offset + 1] = (uint8)(value >> 8);
        }
        return;
    }
    if (hardware_register(bank, address) && address != 0xffffu) {
        pace_hardware(address);
        WriteRegWord(address, value);
        return;
    }
#if defined(SNESRECOMP_FAST_BUS_HIROM_SIZE)
    Cart *const chip = chip_word(bank, address);
    if (chip != NULL) {
        const bool status = (address & 0x1000u) != 0u;
        chip->dsp1_ops->write(chip->dsp1, status, (uint8)value);
        chip->dsp1_ops->write(chip->dsp1, status, (uint8)(value >> 8));
        return;
    }
#endif
    cpu_write8(cpu, bank, address, (uint8)value);
    cpu_write8(cpu, (uint8)(bank + (address == 0xffffu)),
               (uint16)(address + 1u), (uint8)(value >> 8));
}

void cpu_state_init(CpuState *cpu, uint8 *ram) {
    memset(cpu, 0, sizeof(*cpu));
    cpu->S = 0x01ffu;
    cpu->P = CPU_P_M | CPU_P_X | CPU_P_I;
    cpu->m_flag = 1u;
    cpu->x_flag = 1u;
    cpu->emulation = 1u;
    cpu->_flag_I = 1u;
    cpu->ram = ram;
}

#if !SNESRECOMP_MINIMAL_ENTRY_DIAGNOSTICS
void cpu_dbg_funcname(const char *name) { (void)name; }
#endif

/* Diagnostic switches are fixed for the process; read each once instead of
 * walking the environment on every suppressed call or dispatch miss. */
static int env_flag_present(int *cached, const char *name) {
    if (*cached < 0) *cached = getenv(name) != NULL;
    return *cached;
}

void sr_indirect_suppressed_log(CpuState *cpu, uint32 site_pc24,
                                uint8 bank, uint16 table_base,
                                uint16 x_register) {
    static int s_indirect_log = -1;
    uint16 address;
    uint16 target;
    if (!env_flag_present(&s_indirect_log, "SNESRECOMP_INDIRECT_LOG")) return;
    address = (uint16)(table_base + x_register);
    target = cpu_read16(cpu, bank, address);
    fprintf(stderr,
            "[indirlog] site=$%06X table=$%02X:%04X X=$%04X target=$%04X m=%u x=%u\n",
            site_pc24 & 0xffffffu, bank, table_base, x_register, target,
            cpu->m_flag & 1u, cpu->x_flag & 1u);
}

static RecompReturn (*dispatch_lookup(CpuState *cpu, uint32 pc24))(CpuState *) {
    unsigned low = 0u;
    unsigned high = g_dispatch_table_count;
    while (low < high) {
        unsigned middle = low + (high - low) / 2u;
        if (g_dispatch_table[middle].pc24 < pc24) low = middle + 1u;
        else high = middle;
    }
    if (low < g_dispatch_table_count && g_dispatch_table[low].pc24 == pc24) {
        unsigned mx = ((cpu->m_flag & 1u) << 1) | (cpu->x_flag & 1u);
        return g_dispatch_table[low].variant[mx];
    }
    return NULL;
}

static RecompReturn (*dispatch_lookup_mirrored_slow(CpuState *cpu, uint32 pc24,
                                                    int *mirrored))(CpuState *) {
    RecompReturn (*function)(CpuState *) = dispatch_lookup(cpu, pc24);
    uint8 bank = (uint8)(pc24 >> 16);
    *mirrored = 0;
    if (function == NULL && (bank < 0x40u ||
                             (bank >= 0x80u && bank < 0xc0u))) {
        function = dispatch_lookup(cpu, pc24 ^ 0x800000u);
        *mirrored = function != NULL;
    }
    return function;
}

#if SNESRECOMP_DISPATCH_CACHE > 0
/* The table is const, so a result depends only on (pc24, M, X).
 * Cache hits and misses to avoid repeated binary searches.
 * Keys carry bit 31 so an empty slot never matches. Bit 30 marks mirroring. */
#ifdef SNESRECOMP_DISPATCH_STATS
unsigned g_sr_dispatch_stats[2];
#endif
enum { kDispatchCacheSize = SNESRECOMP_DISPATCH_CACHE };
static struct {
    uint32 key;
    RecompReturn (*function)(CpuState *);
} s_dispatch_cache[kDispatchCacheSize];

/* Two entries to a set, the more recently used first. Handlers of one table
 * sit a few bytes apart, and folding the address bytes keeps those apart, but
 * two tables in step then share sets: with one entry each they evict each
 * other on every dispatch. */
static NOINLINE RecompReturn (*dispatch_cache_miss(CpuState *cpu, uint32 pc24, uint32 key,
                                                   unsigned set, int *mirrored))(CpuState *) {
    RecompReturn (*function)(CpuState *);
    if ((s_dispatch_cache[set + 1u].key & ~0x40000000u) == key) {
        const uint32 stored = s_dispatch_cache[set + 1u].key;
        function = s_dispatch_cache[set + 1u].function;
        *mirrored = (stored >> 30) & 1u;
        s_dispatch_cache[set + 1u] = s_dispatch_cache[set];
        s_dispatch_cache[set].key = stored;
        s_dispatch_cache[set].function = function;
        return function;
    }
#ifdef SNESRECOMP_DISPATCH_STATS
    --g_sr_dispatch_stats[1];
    ++g_sr_dispatch_stats[0];
#endif
    function = dispatch_lookup_mirrored_slow(cpu, pc24, mirrored);
    s_dispatch_cache[set + 1u] = s_dispatch_cache[set];
    s_dispatch_cache[set].key = key | (*mirrored ? 0x40000000u : 0u);
    s_dispatch_cache[set].function = function;
    return function;
}

static inline RecompReturn (*dispatch_lookup_mirrored(CpuState *cpu, uint32 pc24,
                                                      int *mirrored))(CpuState *) {
    const uint32 key = 0x80000000u | ((uint32)(cpu->m_flag & 1u) << 25) |
                       ((uint32)(cpu->x_flag & 1u) << 24) | (pc24 & 0xffffffu);
    const unsigned set = ((pc24 ^ (pc24 >> 8) ^ (pc24 >> 16)) << 1) &
                         (kDispatchCacheSize - 2u);
#ifdef SNESRECOMP_DISPATCH_STATS
    ++g_sr_dispatch_stats[1];
#endif
    if ((s_dispatch_cache[set].key & ~0x40000000u) == key) {
        *mirrored = (s_dispatch_cache[set].key >> 30) & 1u;
        return s_dispatch_cache[set].function;
    }
    return dispatch_cache_miss(cpu, pc24, key, set, mirrored);
}
#else
#define dispatch_lookup_mirrored dispatch_lookup_mirrored_slow
#endif

static int dispatch_source_is_continuation(CpuState *cpu,
                                           uint32 source_pc24) {
    uint8 source_opcode;
    if ((source_pc24 & 0x00ffffffu) == 0x00ffffffu) return 0;
    source_opcode = cpu_read8(cpu, (uint8)(source_pc24 >> 16),
                              (uint16)source_pc24);
    return source_opcode == 0x60u || source_opcode == 0x6bu;
}

#ifdef SNESRECOMP_CALL_STATS
unsigned long long g_sr_call_stats[SR_STAT_COUNT];
#endif

void cpu_dispatch_diagnostic_reset(void) {
    memset(g_missing_dispatch_warning, 0, sizeof(g_missing_dispatch_warning));
    g_missing_dispatch_warning_count = 0u;
}

unsigned cpu_dispatch_missing_warning_count(void) {
    return g_missing_dispatch_warning_count;
}

uint32 cpu_dispatch_missing_warning_hits(uint32 site_pc24,
                                         uint32 target_pc24) {
    unsigned index;
    site_pc24 &= 0xffffffu;
    target_pc24 &= 0xffffffu;
    for (index = 0u; index < g_missing_dispatch_warning_count; ++index) {
        const MissingDispatchWarning *entry =
            &g_missing_dispatch_warning[index];
        if (entry->site_pc24 == site_pc24 &&
            entry->target_pc24 == target_pc24) return entry->hits;
    }
    return 0u;
}

static int missing_dispatch_milestone(uint32 hits) {
    if (hits == 0u) return 0;
    while (hits > 1u && hits % 16u == 0u) hits /= 16u;
    return hits == 1u;
}

static void dispatch_missing_body_warn(CpuState *cpu, uint32 site_pc24,
                                       uint32 target_pc24) {
    static int s_warning_disabled = -1;
    MissingDispatchWarning *entry = NULL;
    unsigned index;
    site_pc24 &= 0xffffffu;
    target_pc24 &= 0xffffffu;
    if (env_flag_present(&s_warning_disabled,
                         "SNESRECOMP_NO_DISPATCH_MISSING_WARNING")) return;
    for (index = 0u; index < g_missing_dispatch_warning_count; ++index) {
        MissingDispatchWarning *candidate =
            &g_missing_dispatch_warning[index];
        if (candidate->site_pc24 == site_pc24 &&
            candidate->target_pc24 == target_pc24) {
            entry = candidate;
            break;
        }
    }
    if (entry == NULL) {
        if (g_missing_dispatch_warning_count >= kMissingDispatchCapacity)
            return;
        entry = &g_missing_dispatch_warning[g_missing_dispatch_warning_count++];
        entry->site_pc24 = site_pc24;
        entry->target_pc24 = target_pc24;
    }
    if (entry->hits != UINT32_MAX) ++entry->hits;
    if (!missing_dispatch_milestone(entry->hits)) return;
    fprintf(stderr,
            "[dispatch-missing] %s site=$%06X target=$%06X M%uX%u "
            "S=$%04X frame=%d has no generated body (hits=%u).\n"
            "[dispatch-missing] A repeated hit usually means a data-driven "
            "script handler is being skipped; run dispatch-census and "
            "regenerate after adding or learning the target.\n",
            g_last_recomp_func != NULL ? g_last_recomp_func : "?",
            site_pc24, target_pc24, cpu->m_flag & 1u, cpu->x_flag & 1u,
            cpu->S, snes_frame_counter, entry->hits);
}

static void record_dispatch(uint32 pc24, uint32 source_pc24, CpuState *cpu,
                            int found, int mirrored, int trapped, int pushed,
                            const char *label) {
    if (sr_runner_event_enabled(SR_EVENT_MASK_DYNAMIC_DISPATCH)) {
        SrRunnerEvent runner_event = {0};
        int continuation = !pushed && dispatch_source_is_continuation(cpu, source_pc24);
        runner_event.type = SR_EVENT_DYNAMIC_DISPATCH;
        runner_event.frame_counter = snes_frame_counter >= 0
            ? (uint64)snes_frame_counter : 0u;
        runner_event.flags =
            (found ? SR_EVENT_DISPATCH_FOUND : 0u) |
            (mirrored ? SR_EVENT_DISPATCH_MIRRORED : 0u) |
            (continuation ? SR_EVENT_DISPATCH_CONTINUATION : 0u) |
            (trapped ? SR_EVENT_DISPATCH_TRAPPED : 0u);
        runner_event.cpu_flags =
            (cpu->m_flag ? SR_CPU_STATE_M_FLAG : 0u) |
            (cpu->x_flag ? SR_CPU_STATE_X_FLAG : 0u) |
            (cpu->emulation ? SR_CPU_STATE_EMULATION : 0u) |
            (cpu->host_return_valid ? SR_CPU_STATE_HOST_RETURN_VALID : 0u);
        runner_event.pc24 = pc24 & 0x00ffffffu;
        runner_event.source_pc24 = source_pc24 & 0x00ffffffu;
        runner_event.register_x = cpu->X;
        runner_event.stack_pointer = cpu->S;
        runner_event.label = label;
        sr_runner_emit_event(g_snes, SR_EVENT_MASK_DYNAMIC_DISPATCH,
                             &runner_event);
    }
}

void cpu_trace_resolved_dispatch(CpuState *cpu, uint32 pc24,
                                 uint32 source_pc24) {
    record_dispatch(pc24 & 0xffffffu, source_pc24 & 0xffffffu, cpu, 1, 0,
                    0, 0, NULL);
}

void cpu_trace_trapped_dispatch(CpuState *cpu, uint32 pc24,
                                uint32 source_pc24) {
    RecompReturn (*function)(CpuState *);
    int mirrored;
    if (!sr_runner_event_enabled(SR_EVENT_MASK_DYNAMIC_DISPATCH)) return;
    pc24 &= 0xffffffu;
    function = dispatch_lookup_mirrored(cpu, pc24, &mirrored);
    record_dispatch(pc24, source_pc24 & 0xffffffu, cpu,
                    function != NULL, mirrored, 1, 0, NULL);
}

void cpu_trace_missing_pushed_target(CpuState *cpu, uint32 pc24,
                                     uint32 source_pc24) {
    int mirrored;
    if (!sr_runner_event_enabled(SR_EVENT_MASK_DYNAMIC_DISPATCH)) return;
    pc24 &= 0xffffffu;
    if (dispatch_lookup_mirrored(cpu, pc24, &mirrored) != NULL) return;
    /* The generated native-stack check proved this word/frame was pushed
     * below the active caller frame. An RTS/RTL opcode alone must not hide
     * its missing handler as an ordinary return continuation. */
    record_dispatch(pc24, source_pc24 & 0xffffffu, cpu, 0, 0, 1, 1, NULL);
}

/* Run a body the registry resolved: the recursion guard, the target's bank,
 * an unpaired host return and any live transport, then the body itself. */
static inline RecompReturn dispatch_enter(CpuState *cpu, uint32 pc24,
                                          RecompReturn (*function)(CpuState *),
                                          uint16 miss_restore_stack,
                                          uint32 source_pc24) {
    unsigned index;
    unsigned live = 0u;
    for (index = 0u; index < g_dispatch_depth_count; ++index) {
        if (g_dispatch_depth[index] == pc24) ++live;
    }
    if (live >= 24u) {
        if (sr_runner_event_enabled(SR_EVENT_MASK_ERROR)) {
            sr_runner_emit_error(
                g_snes, SR_RUNNER_ERROR_DISPATCH_RECURSION_LIMIT,
                SR_EVENT_ERROR_RECOVERABLE, pc24, source_pc24,
                "dispatch-recursion-limit");
        }
        cpu->S = miss_restore_stack;
        return RECOMP_RETURN_NORMAL;
    }
    /* A registry body may be shared with a mirrored bank, but native PB is
     * the actual control-flow target. In particular an unpaired RTL can
     * arrive here with the dispatcher's previous PB still live. Install it
     * on every driver iteration, after any legacy target redirection, before
     * the compiled body reads a PB-relative jump table or executes PHK. */
    cpu->PB = (uint8)(pc24 >> 16);
    cpu->host_return_valid = 0u;
    /* Native HLE continuations select their authored registry body while
     * retaining the unsplit body's live PB/hint, including entry observers.
     * The generated prologue still consumes the independent owner metadata. */
    sr_apply_native_continuation_transport(cpu);
    if (g_dispatch_depth_count < kDispatchDepthCapacity) {
        g_dispatch_depth[g_dispatch_depth_count++] = pc24;
        {
            RecompReturn result = function(cpu);
            --g_dispatch_depth_count;
            return result;
        }
    }
    return function(cpu);
}

static NOINLINE RecompReturn dispatch_once_general(
        CpuState *cpu, uint32 pc24, uint16 miss_restore_stack, uint32 source_pc24,
        RecompReturn (*function)(CpuState *), int mirrored);

RecompReturn sr_dispatch_once_from(CpuState *cpu, uint32 pc24,
                                  uint16 miss_restore_stack,
                                  uint32 source_pc24) {
    RecompReturn (*function)(CpuState *);
    int mirrored;
    pc24 &= 0xffffffu;
    source_pc24 &= 0xffffffu;
    function = sr_take_dispatch_leaf(cpu, pc24);
    SR_CALL_STAT(function != NULL ? SR_STAT_DISPATCH_LEAF : SR_STAT_DISPATCH_ONCE);
    mirrored = 0;
    if (function == NULL) function = dispatch_lookup_mirrored(cpu, pc24, &mirrored);
    /* A body was found and nobody is listening for dispatches: nothing is left
     * of the general path but running it. */
    if (function != NULL
#if !SNESRECOMP_SEMANTIC_DISPATCH_TRACE
        && !sr_runner_event_enabled(SR_EVENT_MASK_DYNAMIC_DISPATCH)
#endif
        )
        return dispatch_enter(cpu, pc24, function, miss_restore_stack, source_pc24);
    return dispatch_once_general(cpu, pc24, miss_restore_stack, source_pc24, function,
                                 mirrored);
}

static NOINLINE RecompReturn dispatch_once_general(
        CpuState *cpu, uint32 pc24, uint16 miss_restore_stack, uint32 source_pc24,
        RecompReturn (*function)(CpuState *), int mirrored) {
    unsigned index;
#if !SNESRECOMP_SEMANTIC_DISPATCH_TRACE
    record_dispatch(pc24, source_pc24, cpu, function != NULL, mirrored,
                    0, 0, g_last_recomp_func);
#endif
    if (function == NULL &&
        !dispatch_source_is_continuation(cpu, source_pc24)) {
        uint8 opcode = cpu_read8(cpu, (uint8)(pc24 >> 16), (uint16)pc24);
        if (opcode != 0x60u && opcode != 0x6bu) {
            dispatch_missing_body_warn(cpu, source_pc24, pc24);
        }
    }

    if (function == NULL && g_rtl_game_execution != NULL &&
        g_rtl_game_execution->recover_dispatch_miss != NULL &&
        g_rtl_game_execution->recover_dispatch_miss(source_pc24, pc24)) {
        uint8 bank = (uint8)(pc24 >> 16);
        uint16 address = (uint16)pc24;
        uint8 opcode = cpu_read8(cpu, bank, address);
        uint32 followed = 0xffffffffu;
        if (opcode == 0x80u) {
            int8 delta = (int8)cpu_read8(cpu, bank, (uint16)(address + 1u));
            followed = ((uint32)bank << 16) |
                       (uint16)(address + 2u + delta);
        } else if (opcode == 0x82u) {
            int16 delta = (int16)cpu_read16(cpu, bank, (uint16)(address + 1u));
            followed = ((uint32)bank << 16) |
                       (uint16)(address + 3u + delta);
        }
        if (followed != 0xffffffffu) {
            function = dispatch_lookup_mirrored(cpu, followed, &mirrored);
            if (function != NULL) pc24 = followed;
        }
        if (function == NULL) {
            /* The game-approved target is a data-driven handler that has no
             * emitted body. Model its return instead of treating the miss as
             * a return from the surrounding host function: the next word on
             * the 65816 stack is the handler's RTS continuation, and that
             * continuation may contain width-restoring REP/SEP instructions. */
            uint16 return_address =
                (uint16)cpu_read8(cpu, 0u, (uint16)(cpu->S + 1u));
            return_address |=
                (uint16)cpu_read8(cpu, 0u, (uint16)(cpu->S + 2u)) << 8;
            cpu->S = (uint16)(cpu->S + 2u);
            pc24 = ((uint32)bank << 16) |
                   (uint16)(return_address + 1u);
            function = dispatch_lookup_mirrored(cpu, pc24, &mirrored);
        }
    }

    for (index = 0u; function == NULL && index < 8u; ++index) {
        uint8 bank = (uint8)(pc24 >> 16);
        uint8 opcode = cpu_read8(cpu, bank, (uint16)pc24);
        uint16 return_address;
        if (opcode != 0x60u && opcode != 0x6bu) break;
        return_address = (uint16)cpu_read8(cpu, 0u, (uint16)(cpu->S + 1u));
        return_address |= (uint16)cpu_read8(cpu, 0u,
                                            (uint16)(cpu->S + 2u)) << 8;
        cpu->S = (uint16)(cpu->S + 2u);
        if (opcode == 0x6bu) {
            bank = cpu_read8(cpu, 0u, (uint16)(cpu->S + 1u));
            ++cpu->S;
        }
        pc24 = ((uint32)bank << 16) | (uint16)(return_address + 1u);
        function = dispatch_lookup_mirrored(cpu, pc24, &mirrored);
    }

    if (function == NULL) {
        if (sr_runner_event_enabled(SR_EVENT_MASK_ERROR)) {
            sr_runner_emit_error(
                g_snes, SR_RUNNER_ERROR_DISPATCH_MISS,
                SR_EVENT_ERROR_RECOVERABLE, pc24, source_pc24,
                "dispatch-miss");
        }
        cpu->S = miss_restore_stack;
        return RECOMP_RETURN_NORMAL;
    }
    return dispatch_enter(cpu, pc24, function, miss_restore_stack, source_pc24);
}

RecompReturn cpu_dispatch_pc_from(CpuState *cpu, uint32 pc24,
                                  uint16 miss_restore_stack,
                                  uint32 source_pc24) {
    for (;;) {
        RecompReturn result = sr_dispatch_once_from(cpu, pc24, miss_restore_stack,
                                            source_pc24);
        /* A pending adopted transfer belongs to an outer paired-tail driver. */
        if (result != RECOMP_RETURN_TAILCALL || g_sr_paired_tail_owner != NULL)
            return result;
        pc24 = g_tailcall_pc24;
        miss_restore_stack = g_tailcall_miss_s;
        source_pc24 = g_tailcall_src24;
    }
}

RecompReturn cpu_dispatch_pc(CpuState *cpu, uint32 pc24,
                             uint16 miss_restore_stack) {
    return cpu_dispatch_pc_from(cpu, pc24, miss_restore_stack, 0xffffffu);
}

SrNativeContinuationLeaf sr_lookup_indirect_dispatch(CpuState *cpu, uint32 pc24) {
    int mirrored;
    return dispatch_lookup_mirrored(cpu, pc24 & 0xffffffu, &mirrored);
}

int cpu_dispatch_has_entry(CpuState *cpu, uint32 pc24) {
    int mirrored;
    return dispatch_lookup_mirrored(cpu, pc24 & 0xffffffu, &mirrored) != NULL;
}
