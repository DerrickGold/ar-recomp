// DSP-1 device: the uPD77C25 core plus the cartridge-facing policy. The core is
// adapted from Snaggletooth (see THIRD_PARTY_NOTICES.md). This wrapper is project code.
#include "dsp1.h"

#include "cart.h"
#include "cart_map.h"

extern "C" {
#include "saveload.h"  // a C header with no linkage guards of its own
}

#include <cstdio>
#include <cstring>
#include <new>

#include "snaggletooth/upd77c25/upd77c25.h"
#include "snesrecomp/dsp1_program.h"
#if defined(SNESRECOMP_DSP1_DIRECT_PROJECTION)
extern "C" {
#define _Noreturn __attribute__((noreturn))
#include "snesrecomp/game/cpu.h"
#undef _Noreturn
#include "snesrecomp/runner.h"
extern SrEventMask g_sr_runner_event_mask;
#include "cart.h"
#include "snes.h"
extern Snes* g_snes;
extern uint32_t g_sr_dsp1_projection_stats[5];
Dsp1* sr_dsp1_project06_begin(CpuState*, uint8_t);
void sr_dsp1_project06_submit(Dsp1*, uint16_t, uint16_t, uint16_t);
uint16_t sr_dsp1_project06_read(CpuState*, uint8_t, uint16_t, unsigned);
}
#endif

namespace {

using snaggletooth::Upd77c25;
using snaggletooth::Upd77c25Program;
using snaggletooth::Upd77c25State;

constexpr unsigned kProgramWords = 2048;
constexpr unsigned kDataWords = 1024;
constexpr unsigned kProgramBytes = kProgramWords * 3;
// A command's longest stretch between waits is a few hundred instructions. The budget
// only bounds a program that never waits again.
constexpr unsigned kAccessCycleBudget = 1u << 18;

void decode(const std::uint8_t* image, bool bigEndian, Upd77c25Program& program) {
  for (unsigned i = 0; i < kProgramWords; ++i) {
    const std::uint8_t* w = image + i * 3;
    program.code[i] = bigEndian ? std::uint32_t{w[0]} << 16 | std::uint32_t{w[1]} << 8 | w[2]
                                : std::uint32_t{w[2]} << 16 | std::uint32_t{w[1]} << 8 | w[0];
  }
  for (unsigned i = 0; i < kDataWords; ++i) {
    const std::uint8_t* w = image + kProgramBytes + i * 2;
    program.data[i] = static_cast<std::uint16_t>(bigEndian ? w[0] << 8 | w[1] : w[1] << 8 | w[0]);
  }
}


}  // namespace

// The interpreter: the program image and the core running it.
struct Dsp1Interpreter {
  Upd77c25Program program;
  Upd77c25 chip{program};
  std::uint64_t cycles = 0;
  bool stalled = false;

  // The program waits for the host in a jump-on-RQM loop. RQM alone is not that wait:
  // reading DR sets it while the program still has work to do before its next access.
  // Parked means RQM is set and the word at PC is a JRQM going backward or to itself.
  bool parked() const {
    if (!chip.requestingHost()) return false;
    const std::uint16_t pc = chip.state().pc;
    const std::uint32_t word = program.code[pc & (kProgramWords - 1)];
    const bool jump = ((word >> 22) & 0x3u) == 0x2u;
    const auto branch = static_cast<std::uint16_t>((word >> 13) & 0x1FFu);
    const unsigned target = (word >> 2) & (kProgramWords - 1);
    return jump && branch == static_cast<std::uint16_t>(snaggletooth::Upd77c25Branch::Jrqm) &&
           target <= pc;
  }

  void runToWait() {
    for (unsigned i = 0; i < kAccessCycleBudget; ++i) {
      if (parked()) return;
      chip.stepCycle();
      ++cycles;
    }
    if (!stalled) {
      const Upd77c25State& state = chip.state();
      std::fprintf(stderr, "DSP-1: the program did not return to a wait for the host "
                           "(pc=%03X sr=%04X dr=%04X)\n", state.pc, state.sr, state.dr);
    }
    stalled = true;
  }

  void powerOn() {
    chip.restore(Upd77c25State{});
    chip.reset();
    stalled = false;
    runToWait();
  }

  // DSP-1 command 00: 0.5 * 0.25 in Q15.
  bool multiplies() {
    powerOn();
    const std::uint8_t request[] = {0x00, 0x00, 0x40, 0x00, 0x20};
    for (const std::uint8_t byte : request) {
      chip.hostWrite(byte);
      runToWait();
    }
    const unsigned low = chip.hostRead(false);
    runToWait();
    const unsigned high = chip.hostRead(false);
    runToWait();
    return !stalled && (low | high << 8) == 0x1000u;
  }
};

// The translated program's state as the interpreter's, and back.
static Upd77c25State toInterpreter(const SrUpd77c25State& n) {
  Upd77c25State s;
  s.product = n.product;
  s.pc = n.pc;
  s.rp = n.rp;
  for (unsigned i = 0; i < 4; ++i) s.stack[i] = n.stack[i];
  s.k = n.k;
  s.l = n.l;
  s.accA = n.acc_a;
  s.accB = n.acc_b;
  s.tr = n.tr;
  s.trb = n.trb;
  s.sr = n.sr;
  s.dr = n.dr;
  for (unsigned i = 0; i < 256; ++i) s.ram[i] = n.ram[i];
  s.dp = n.dp;
  s.sp = n.sp;
  s.flagA = n.flag_a;
  s.flagB = n.flag_b;
  return s;
}

static void fromInterpreter(const Upd77c25State& s, SrUpd77c25State& n) {
  n.product = s.product;
  n.pc = s.pc;
  n.rp = s.rp;
  for (unsigned i = 0; i < 4; ++i) n.stack[i] = s.stack[i];
  n.k = s.k;
  n.l = s.l;
  n.acc_a = s.accA;
  n.acc_b = s.accB;
  n.tr = s.tr;
  n.trb = s.trb;
  n.sr = s.sr;
  n.dr = s.dr;
  for (unsigned i = 0; i < 256; ++i) n.ram[i] = s.ram[i];
  n.dp = s.dp;
  n.sp = s.sp;
  n.flag_a = s.flagA;
  n.flag_b = s.flagB;
}


// A device runs the interpreter, a translated program, or both in step. With both, the
// interpreter answers and every access checks the translation against it.
struct Dsp1 {
  Dsp1Interpreter* interpreter = nullptr;
  const SrDsp1Program* native = nullptr;
  SrUpd77c25State state{};  // the translated program's
  std::uint64_t checked = 0;
  bool diverged = false;
#if defined(SNESRECOMP_DSP1_DIRECT_PROJECTION)
  bool project_firmware = false;
  bool project_active = false;

#endif
  ~Dsp1() {
#if defined(SNESRECOMP_DSP1_DIRECT_PROJECTION)
    if (interpreter && project_firmware) {
      std::fprintf(stderr, "Direct DSP-1 $06: %u submitted, %u result bytes, %u status bytes, "
                           "%u input guard misses, %u read checks\n",
                   g_sr_dsp1_projection_stats[0], g_sr_dsp1_projection_stats[1],
                   g_sr_dsp1_projection_stats[2], g_sr_dsp1_projection_stats[3],
                   g_sr_dsp1_projection_stats[4]);
    }
#endif
    delete interpreter;
  }

  void resetNative() {
#if defined(SNESRECOMP_DSP1_DIRECT_PROJECTION)
    project_active = false;
#endif
    state.pc = 0;
    state.flag_a = 0;
    state.flag_b = 0;
    state.sr = 0;
    state.rp = 0x3FF;
    state.stalled = 0;
    native->run(&state);
  }

  void powerOnNative() {
    const std::uint64_t cycles = state.cycles;
    state = SrUpd77c25State{};
    state.cycles = cycles;
    resetNative();
  }

  // The two must agree on the whole chip after every run to a wait.
  void check(const char* after) {
    ++checked;
    if (diverged) return;
    const Upd77c25State expected = interpreter->chip.state();
    const Upd77c25State actual = toInterpreter(state);
    if (expected == actual && interpreter->cycles == state.cycles) return;
    diverged = true;
    const char* field = "ram";
    if (expected.pc != actual.pc) field = "pc";
    else if (expected.accA != actual.accA) field = "accA";
    else if (expected.accB != actual.accB) field = "accB";
    else if (expected.flagA != actual.flagA) field = "flagA";
    else if (expected.flagB != actual.flagB) field = "flagB";
    else if (expected.dr != actual.dr) field = "dr";
    else if (expected.sr != actual.sr) field = "sr";
    else if (expected.dp != actual.dp) field = "dp";
    else if (expected.rp != actual.rp) field = "rp";
    else if (expected.k != actual.k || expected.l != actual.l) field = "k/l";
    else if (expected.product != actual.product) field = "product";
    else if (expected.tr != actual.tr || expected.trb != actual.trb) field = "tr/trb";
    else if (expected.sp != actual.sp || expected.stack != actual.stack) field = "stack";
    else if (expected == actual) field = "cycle count";
    std::fprintf(stderr, "DSP-1: the translated program left the interpreter at access %llu, "
                         "after a %s (%s: pc %03X/%03X dr %04X/%04X cycles %llu/%llu)\n",
                 static_cast<unsigned long long>(checked), after, field, expected.pc, actual.pc,
                 expected.dr, actual.dr, static_cast<unsigned long long>(interpreter->cycles),
                 static_cast<unsigned long long>(state.cycles));
  }
};

extern "C" {

Dsp1* dsp1_create(const uint8_t* firmware, size_t firmware_byte_size,
                  SrDsp1FirmwareLayout layout) {
  if (firmware == nullptr || firmware_byte_size != SR_DSP1_FIRMWARE_BYTE_COUNT) return nullptr;
  Dsp1* dsp = new (std::nothrow) Dsp1;
  if (dsp == nullptr) return nullptr;
  Dsp1Interpreter* interpreter = dsp->interpreter = new (std::nothrow) Dsp1Interpreter;
  if (interpreter == nullptr) {
    delete dsp;
    return nullptr;
  }
  if (layout == SR_DSP1_FIRMWARE_DETECT) {
    decode(firmware, false, interpreter->program);
    if (!interpreter->multiplies()) {
      decode(firmware, true, interpreter->program);
      if (!interpreter->multiplies()) {
        delete dsp;
        return nullptr;
      }
    }
  } else {
    decode(firmware, layout == SR_DSP1_FIRMWARE_BIG_ENDIAN, interpreter->program);
  }
  interpreter->cycles = 0;
  interpreter->powerOn();
  return dsp;
}

Dsp1* dsp1_create_translated(const SrDsp1Program* program, const uint8_t* check_firmware,
                             size_t firmware_byte_size, SrDsp1FirmwareLayout layout) {
  if (program == nullptr || program->struct_size < sizeof(SrDsp1Program) ||
      program->run == nullptr)
    return nullptr;
  Dsp1* dsp = check_firmware != nullptr
                  ? dsp1_create(check_firmware, firmware_byte_size, layout)
                  : new (std::nothrow) Dsp1;
  if (dsp == nullptr) return nullptr;
  dsp->native = program;
#if defined(SNESRECOMP_DSP1_DIRECT_PROJECTION)
  dsp->project_firmware = program->image_sha256 &&
      std::strcmp(program->image_sha256, "91e87d11e1c30d172556bed2211cce2efa94ba595f58c5d264809ef4d363a97b") == 0;
#endif
  dsp->powerOnNative();
  if (dsp->interpreter != nullptr) dsp->check("power-on");
  return dsp;
}

void dsp1_free(Dsp1* dsp) { delete dsp; }

void dsp1_reset(Dsp1* dsp) {
  if (dsp == nullptr) return;
  if (dsp->interpreter != nullptr) {
    dsp->interpreter->chip.reset();
    dsp->interpreter->stalled = false;
    dsp->interpreter->runToWait();
  }
  if (dsp->native != nullptr) {
    dsp->resetNative();
    if (dsp->interpreter != nullptr) dsp->check("reset");
  }
}

uint8_t dsp1_read(Dsp1* dsp, bool status) {
  if (dsp == nullptr) return 0;
  std::uint8_t value = 0;
  if (dsp->native != nullptr) {
    value = sr_upd77c25_host_read(&dsp->state, status);
    if (!status) dsp->native->run(&dsp->state);
  }
  if (dsp->interpreter != nullptr) {
    value = dsp->interpreter->chip.hostRead(status);
    if (!status) {
      dsp->interpreter->runToWait();
      if (dsp->native != nullptr) dsp->check("read");
    }
  }
  return value;
}

void dsp1_write(Dsp1* dsp, bool status, uint8_t value) {
  if (dsp == nullptr || status) return;
#if defined(SNESRECOMP_DSP1_DIRECT_PROJECTION)
  dsp->project_active = false;
#endif
  if (dsp->native != nullptr) {
    sr_upd77c25_host_write(&dsp->state, value);
    dsp->native->run(&dsp->state);
  }
  if (dsp->interpreter != nullptr) {
    dsp->interpreter->chip.hostWrite(value);
    dsp->interpreter->runToWait();
    if (dsp->native != nullptr) dsp->check("write");
  }
}

void dsp1_saveload(Dsp1* dsp, SaveLoadInfo* info) {
  if (dsp == nullptr || info == nullptr) return;
  // One layout whichever way the device runs, so a snapshot moves between them.
  Upd77c25State state =
      dsp->interpreter != nullptr ? dsp->interpreter->chip.state() : toInterpreter(dsp->state);
  saveload_u32(info, &state.product);
  saveload_u16(info, &state.pc);
  saveload_u16(info, &state.rp);
  saveload_u16_array(info, state.stack.data(), state.stack.size());
  saveload_u16(info, &state.k);
  saveload_u16(info, &state.l);
  saveload_u16(info, &state.accA);
  saveload_u16(info, &state.accB);
  saveload_u16(info, &state.tr);
  saveload_u16(info, &state.trb);
  saveload_u16(info, &state.sr);
  saveload_u16(info, &state.dr);
  saveload_u16_array(info, state.ram.data(), state.ram.size());
  saveload_u8(info, &state.dp);
  saveload_u8(info, &state.sp);
  saveload_u8(info, &state.flagA);
  saveload_u8(info, &state.flagB);
#if defined(SNESRECOMP_DSP1_DIRECT_PROJECTION)
  // Keep protocol ownership local to an uninterrupted projection.
  dsp->project_active = false;
#endif
  // A save leaves the state as it was; a load has just filled it in.
  if (dsp->interpreter != nullptr) dsp->interpreter->chip.restore(state);
  if (dsp->native != nullptr) {
    fromInterpreter(state, dsp->state);
    if (dsp->interpreter != nullptr) dsp->state.cycles = dsp->interpreter->cycles;
  }
}

bool dsp1_stalled(const Dsp1* dsp) {
  if (dsp == nullptr) return false;
  return dsp->interpreter != nullptr ? dsp->interpreter->stalled : dsp->state.stalled != 0;
}

bool dsp1_diverged(const Dsp1* dsp) { return dsp != nullptr && dsp->diverged; }

uint64_t dsp1_checked_accesses(const Dsp1* dsp) { return dsp != nullptr ? dsp->checked : 0; }

uint64_t dsp1_cycle_count(const Dsp1* dsp) {
  if (dsp == nullptr) return 0;
  return dsp->interpreter != nullptr ? dsp->interpreter->cycles : dsp->state.cycles;
}

const Dsp1Ops g_dsp1_ops = {dsp1_free, dsp1_reset, dsp1_read, dsp1_write, dsp1_saveload};

bool cart_attach_dsp1_device(Cart *cart, Dsp1 *dsp) {
    if (cart == NULL || dsp == NULL || cart->type != SR_CART_MAPPING_HIROM) {
        dsp1_free(dsp);
        return false;
    }
    cart_set_chip(cart, SR_CART_CHIP_NONE);
    cart->dsp1 = dsp;
    cart->dsp1_ops = &g_dsp1_ops;
    cart->chip = SR_CART_CHIP_DSP1;
    return true;
}

bool cart_attach_dsp1(Cart *cart, const uint8_t *firmware,
                      size_t firmware_byte_size) {
    if (cart == NULL || cart->type != SR_CART_MAPPING_HIROM) return false;
    return cart_attach_dsp1_device(
        cart, dsp1_create(firmware, firmware_byte_size,
                          SR_DSP1_FIRMWARE_DETECT));
}

bool cart_attach_dsp1_program(Cart *cart, const struct SrDsp1Program *program,
                              const uint8_t *check_firmware,
                              size_t firmware_byte_size) {
    if (cart == NULL || cart->type != SR_CART_MAPPING_HIROM) return false;
    return cart_attach_dsp1_device(
        cart, dsp1_create_translated(program, check_firmware, firmware_byte_size,
                                     SR_DSP1_FIRMWARE_DETECT));
}

}  // extern "C"

#if defined(SNESRECOMP_DSP1_DIRECT_PROJECTION)
// Direct projection protocol for the verified DSP-1 firmware.
static Dsp1* projectDevice(uint8_t bank, uint16_t address) {
  Cart* cart = g_snes ? g_snes->cart : nullptr;
  return cart && cart_chip_window(cart, bank, address) ? cart->dsp1 : nullptr;
}

static void projectOracleWrite(Dsp1* dsp, uint8_t value) {
  dsp->interpreter->chip.hostWrite(value);
  dsp->interpreter->runToWait();
}

static uint8_t projectOracleRead(Dsp1* dsp, bool status) {
  const uint8_t result = dsp->interpreter->chip.hostRead(status);
  if (!status) dsp->interpreter->runToWait();
  return result;
}

extern "C" {

uint32_t g_sr_dsp1_projection_stats[5];  // submitted, result reads (bytes), status bytes, guard misses, result checks

Dsp1* sr_dsp1_project06_begin(CpuState* cpu, uint8_t command) {
  // At the four input sites the only intervening accesses are direct-page
  // WRAM. Verify the CPU ranges as well as the cart route and firmware wait.
  Dsp1* dsp = projectDevice(cpu->DB, 0x6000);
  if (command == 6 && cpu->D == 0 && cpu->X < 0x1f00 && dsp && dsp->project_firmware &&
      !dsp->state.stalled && dsp->state.pc == 4 && dsp->state.sr == 0x8400u &&
      dsp->state.dr == 0x0080 && dsp->state.acc_b == 0x00c0 &&
      !(g_sr_runner_event_mask & (SR_EVENT_MASK_MEMORY_WRITE | SR_EVENT_MASK_EXECUTION_BLOCK | SR_EVENT_MASK_REGISTER_ACCESS))) {
    return dsp;
  }
  ++g_sr_dsp1_projection_stats[3];
  return nullptr;
}

void sr_dsp1_project06_submit(Dsp1* dsp, uint16_t x, uint16_t y, uint16_t z) {
  // Firmware $004 through the waits at $3A4, $3A8 and $3AC. Only the third
  // word initiates the projection. Preserve the state after all seven bytes.
  SrUpd77c25State& s = dsp->state;
  s.acc_a = 0;
  s.acc_b = 0;
  s.flag_a = SR_UPD77C25_FLAG_Z;
  s.flag_b = SR_UPD77C25_FLAG_Z;
  s.dp = 0x9c;
  s.ram[0xbc] = x;
  s.ram[0x3c] = x & 0x8000u ? 0xffffu : 0;
  s.ram[0xac] = y;
  s.ram[0x2c] = y & 0x8000u ? 0xffffu : 0;
  s.k = y;
  s.l = 1;
  s.product = sr_upd77c25_product(y, 1);
  s.dr = z;
  s.sr = 0;
  s.pc = 0x3ac;
  s.cycles += 22u;
  dsp->native->run(&s);
  dsp->project_active = s.pc == 0x414 && !s.stalled;
  ++g_sr_dsp1_projection_stats[0];
  if (dsp->interpreter) {
    projectOracleWrite(dsp, 6);
    const uint16_t words[] = {x, y, z};
    for (uint16_t word : words) {
      projectOracleWrite(dsp, static_cast<uint8_t>(word));
      projectOracleWrite(dsp, static_cast<uint8_t>(word >> 8));
    }
    dsp->check("native projection input");
  }
}

uint16_t sr_dsp1_project06_read(CpuState* cpu, uint8_t bank, uint16_t address, unsigned width) {
  Dsp1* dsp = projectDevice(bank, address);
  if (!dsp || !dsp->project_active || dsp->state.stalled ||
      (g_sr_runner_event_mask & SR_EVENT_MASK_REGISTER_ACCESS) ||
      !(dsp->state.sr & SR_UPD77C25_SR_RQM) ||
      (dsp->state.pc != 0x414 && dsp->state.pc != 0x416 && dsp->state.pc != 0)) {
    return width == 1 ? cpu_read8(cpu, bank, address) : cpu_read16(cpu, bank, address);
  }
  SrUpd77c25State& s = dsp->state;
  const bool status = address == 0x7000;
  if (!status && width == 2 && (s.sr & SR_UPD77C25_SR_DRS))
    return cpu_read16(cpu, bank, address);

  uint16_t result;
  if (status) {
    result = static_cast<uint8_t>(s.sr >> 8);
    if (width == 2) result |= result << 8;
    g_sr_dsp1_projection_stats[2] += width;
  } else {
    if (width == 1 && !(s.sr & SR_UPD77C25_SR_DRS)) {
      result = static_cast<uint8_t>(s.dr);
      s.sr |= SR_UPD77C25_SR_DRS;
    } else {
      result = width == 1 ? static_cast<uint8_t>(s.dr >> 8) : s.dr;
      s.sr &= ~SR_UPD77C25_SR_DRS;
      if (s.pc == 0x414) {
        // $414-$415 latch the second result and decrement DP's low nibble.
        s.dr = s.ram[s.dp];
        s.dp = (s.dp & 0xf0u) | ((s.dp - 1u) & 15u);
        s.pc = 0x416;
        s.cycles += 2;
      } else if (s.pc == 0x416) {
        // $416-$418 latch the last result and park on the command epilogue.
        s.dr = s.ram[s.dp];
        s.pc = 0;
        s.cycles += 3;
      } else {
        // $000-$003 restore the command byte port and its ready response.
        s.sr = 0x8400;
        s.dr = 0x0080;
        s.acc_b = 0x00c0;
        s.pc = 4;
        s.cycles += 4;
        dsp->project_active = false;
      }
    }
    g_sr_dsp1_projection_stats[1] += width;
  }

  if (dsp->interpreter) {
    uint16_t expected = projectOracleRead(dsp, status);
    if (width == 2) expected |= static_cast<uint16_t>(projectOracleRead(dsp, status)) << 8;
    if (expected != result) {
      std::fprintf(stderr, "DSP-1: projection response mismatch at %04X (%04X vs %04X)\n",
                   address, result, expected);
      dsp->diverged = true;
    }
    if (!status) dsp->check("native projection result");
    ++g_sr_dsp1_projection_stats[4];
  }
  return result;
}

}  // extern "C"
#endif
