#include "actraiser/actraiser_rtl.h"
#include "actraiser_game.h"
#include "app/settings.h"
#include "support/test_assert.h"

uint8 g_ram[kActRaiserWramSize];
CpuState g_cpu;
Settings g_settings;

static unsigned hit_events;
void ActRaiser_RequestPlayerHit(void) { ++hit_events; }

/* No input, magic cycling or level warp in this fixture. */
SrRunnerHandle *ActRaiser_Runner(void) {
  assert(!"unexpected runner query");
  return NULL;
}
const SnesRunnerApi *ActRaiser_RunnerApi(void) {
  assert(!"unexpected runner API query");
  return NULL;
}
bool ActRaiser_QueryInputState(SrInputStateSnapshot *state) {
  (void)state;
  assert(!"unexpected input query");
  return false;
}
bool ActRaiser_QueryPpuState(SrPpuStateSnapshot *state) {
  (void)state;
  assert(!"unexpected PPU query");
  return false;
}
uint16 cpu_read16(CpuState *cpu, uint8 bank, uint16 address) {
  (void)cpu;
  (void)bank;
  (void)address;
  assert(!"unexpected ROM read");
  return 0;
}
void ActRaiserDeathHeim_Reset(void) { assert(!"unexpected warp"); }

static void ExpectFrozenClock(uint16 time, uint16 time_after_tick) {
  g_ram[kActRaiserWram_ActionTimerStop] = 0;
  g_ram[kActRaiserWram_ActionTimerDivider] = 0;
  ActRaiser_WriteWram16(kActRaiserWram_ActionTimerLow, time);
  for (unsigned frame = 0; frame < 120; ++frame) {
    ActRaiser_ApplyCheats();
    assert(ActRaiser_ReadWram16(kActRaiserWram_ActionTimerLow) == time);
    /* Native $02:BC82 spends a second when decrementing the divider makes it negative. */
    if (--g_ram[kActRaiserWram_ActionTimerDivider] & 0x80) {
      g_ram[kActRaiserWram_ActionTimerDivider] = kActRaiserActionTimerInitialDivider;
      ActRaiser_WriteWram16(kActRaiserWram_ActionTimerLow, time_after_tick);
    }
  }
}

static void TestKnockback(void) {
  const uint16 flags = kActRaiserWram_PlayerFlags;
  const uint16 timer = kActRaiserWram_PlayerInvulnerabilityTimer;
  g_ram[kActRaiserWram_PlayerHp] = 6;
  ActRaiser_WriteWram16(flags, 3 | kActRaiserPlayerFlag_Hurt);
  ActRaiser_WriteWram16(timer, 0xFF00);
  ActRaiser_WriteWram16(kActRaiserWram_PlayerHandler, 0x9884);
  ActRaiser_WriteWram16(kActRaiserWram_PlayerVelocityX, 2);
  ActRaiser_ApplyCheats();
  assert(ActRaiser_ReadWram16(flags) == (3 | kActRaiserPlayerFlag_Hurt));
  assert(hit_events == 0);

  g_settings.cheat_no_knockback = kNoKnockback_On;
  ActRaiser_ApplyCheats();
  assert(g_ram[kActRaiserWram_PlayerHp] == 6);
  assert(ActRaiser_ReadWram16(kActRaiserWram_PlayerHandler) == 0x9884);
  assert(ActRaiser_ReadWram16(kActRaiserWram_PlayerVelocityX) == 2);
  assert(ActRaiser_ReadWram16(flags) == (3 | kActRaiserPlayerFlag_Invulnerable));
  assert(ActRaiser_ReadWram16(timer) == 32);
  assert(hit_events == 1);

  /* The native update owns the countdown, even after switching Off. */
  for (int remaining = 31; remaining >= 0; --remaining) {
    if (remaining == 4) g_settings.cheat_no_knockback = kNoKnockback_Off;
    ActRaiser_WriteWram16(timer, remaining);
    if (!remaining) ActRaiser_WriteWram16(flags, 3);
    ActRaiser_ApplyCheats();
    assert(ActRaiser_ReadWram16(timer) == remaining);
    assert(ActRaiser_ReadWram16(flags) == (remaining ? 0x2003 : 3));
    assert(hit_events == 1);
  }

  g_settings.cheat_no_knockback = kNoKnockback_Retro;
  ActRaiser_ApplyCheats();
  assert(ActRaiser_ReadWram16(timer) == 255);
  assert(ActRaiser_ReadWram16(flags) == 0x2003);
  g_ram[kActRaiserWram_InputHeldHigh] = 0x80;
  g_ram[kActRaiserWram_SelectedMagic] = 1;
  g_ram[kActRaiserWram_WorkingMagicPoints] = 1;
  ActRaiser_ApplyCheats();
  assert(ActRaiser_ReadWram16(flags) == 3);
  g_ram[kActRaiserWram_MagicCastState] = 1;
  ActRaiser_ApplyCheats();
  assert(ActRaiser_ReadWram16(flags) == 0x2003);
  g_settings.cheat_no_knockback = kNoKnockback_On;
  ActRaiser_ApplyCheats();
  assert(ActRaiser_ReadWram16(flags) == 3);
  assert(ActRaiser_ReadWram16(timer) == 0);

  /* Lethal hits still dispatch to the game unless infinite HP saves us. */
  g_ram[kActRaiserWram_PlayerHp] = 0;
  ActRaiser_WriteWram16(flags, 3 | kActRaiserPlayerFlag_Hurt);
  ActRaiser_ApplyCheats();
  assert(ActRaiser_ReadWram16(flags) == (3 | kActRaiserPlayerFlag_Hurt));
  assert(hit_events == 1);
  g_settings.cheat_inf_hp = 1;
  g_ram[kActRaiserWram_PlayerMaximumHp] = 8;
  ActRaiser_ApplyCheats();
  assert(g_ram[kActRaiserWram_PlayerHp] == 8);
  assert(ActRaiser_ReadWram16(flags) == 0x2003);
  assert(hit_events == 2);
}

static void TestHealthAcrossClear(int mode) {
  g_settings.cheat_inf_hp = mode;
  g_ram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_Fillmore;
  g_ram[kActRaiserWram_PlayerMaximumHp] = 12;
  g_ram[kActRaiserWram_PlayerHp] = 5;
  ActRaiser_ApplyCheats();
  assert(g_ram[kActRaiserWram_PlayerHp] == (mode == 1 ? 12 : mode));

  g_ram[kActRaiserWram_ActionTimerStop] = 1;
  /* The clear handler waits for HP == max. It cannot heal down from 20. */
  ActRaiser_ApplyCheats();
  assert(g_ram[kActRaiserWram_PlayerHp] == 12);
  for (int step = -12; step <= 12; ++step) {
    int hp = step < 0 ? -step : step;
    g_ram[kActRaiserWram_PlayerHp] = hp;
    ActRaiser_ApplyCheats();
    assert(g_ram[kActRaiserWram_PlayerHp] == hp);
  }
  g_ram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_NonAction;
  g_ram[kActRaiserWram_ActionTimerStop] = 0;
  g_ram[kActRaiserWram_PlayerHp] = 3;
  ActRaiser_ApplyCheats();
  assert(g_ram[kActRaiserWram_PlayerHp] == 3);

  g_ram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_Fillmore;
  g_ram[kActRaiserWram_PlayerMaximumHp] = 8;
  ActRaiser_ApplyCheats();
  assert(g_ram[kActRaiserWram_PlayerHp] == (mode == 1 ? 8 : mode));
  assert(g_settings.cheat_inf_hp == mode);
}

int main(void) {
  g_settings.cheat_freeze_timer = true;
  g_ram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_NonAction;
  g_ram[kActRaiserWram_ActionTimerDivider] = 7;
  ActRaiser_ApplyCheats();
  assert(g_ram[kActRaiserWram_ActionTimerDivider] == 7);

  g_ram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_Fillmore;
  g_ram[kActRaiserWram_CurrentMap] = 3;
  ExpectFrozenClock(0x0010, 0x0009);

  /* After 0010, the score tally debits one BCD unit every frame down to zero. */
  g_ram[kActRaiserWram_ActionTimerStop] = 1;
  g_ram[kActRaiserWram_ActionTimerDivider] = 7;
  for (int balance = 9; balance >= 0; --balance) {
    ActRaiser_WriteWram16(kActRaiserWram_ActionTimerLow, (uint16)balance);
    ActRaiser_ApplyCheats();
    assert(ActRaiser_ReadWram16(kActRaiserWram_ActionTimerLow) == balance);
    assert(g_ram[kActRaiserWram_ActionTimerDivider] == 7);
    assert(g_ram[kActRaiserWram_ActionTimerStop] == 1);
  }

  /* The next act in the same region loads its own starting time. */
  g_ram[kActRaiserWram_CurrentMap] = 4;
  ExpectFrozenClock(0x0299, 0x0298);
  g_settings.cheat_freeze_timer = false;
  g_ram[kActRaiserWram_ActionTimerDivider] = 0;
  ActRaiser_ApplyCheats();
  assert(g_ram[kActRaiserWram_ActionTimerDivider] == 0);
  TestHealthAcrossClear(1);
  TestHealthAcrossClear(20);
  g_settings.cheat_inf_hp = 0;
  TestKnockback();
  return 0;
}
