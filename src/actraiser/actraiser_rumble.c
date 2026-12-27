#include "actraiser/actraiser_rumble.h"
#include "actraiser_game.h"

#include <stddef.h>

/* The runner may be on a producer thread. Only that thread reads WRAM.
 * One tick owns this observation, including the native collision callbacks. */
static _Thread_local struct {
  const uint8_t *ram;
  uint8_t group, map, hp, casting;
  uint16_t miracle, victim, victim_hp;
  int contact_side;
  RumbleImpact impact;
} tick;

static uint16_t Word(unsigned at) {
  return tick.ram[at] | (tick.ram[at + 1] << 8);
}

static bool Target(uint16_t slot) {
  return slot > kActRaiserWram_PlayerObject &&
      slot < kActRaiserWram_ActionObjectTable +
          kActRaiserActionObjectCount * kActRaiserActionObjectStride &&
      !((slot - kActRaiserWram_ActionObjectTable) % kActRaiserActionObjectStride);
}

static int Side(uint16_t slot) {
  const int dx = (int16_t)(Word(slot + kActRaiserActionObject_WorldX) -
                           Word(kActRaiserWram_PlayerPositionX));
  return dx < -2 ? -1 : dx > 2 ? 1 : 0;
}

void ActRaiserRumble_Begin(const uint8_t *ram) {
  tick.ram = NULL;
  if (ram[kActRaiserWram_TransitionRequest] & kActRaiserTransitionRequestBit) return;
  tick.group = ram[kActRaiserWram_MapGroup];
  tick.map = ram[kActRaiserWram_CurrentMap];
  tick.impact = (RumbleImpact){0};
  tick.ram = ram;
  if (ActRaiser_IsSimulationTown(tick.group, tick.map)) {
    tick.hp = ram[kActRaiserWram_AngelCurrentHp];
    tick.miracle = Word(kActRaiserWram_SimUserMiracleActive);
  } else if (ActRaiser_IsActionMap(tick.group, tick.map) &&
             !ram[kActRaiserWram_ActionTimerStop] && ram[kActRaiserWram_PlayerHp] &&
             ActRaiser_PlayerControlHandler(Word(kActRaiserWram_PlayerHandler))) {
    tick.hp = ram[kActRaiserWram_PlayerHp];
    tick.casting = ram[kActRaiserWram_MagicCastTransition];
    tick.contact_side = 0;
    tick.victim = 0;
  } else {
    tick.ram = NULL;
  }
}

/* $8B67 is a candidate, not proof of contact. The resolver sets the hit
 * flag and subtracts HP before testing another pair. Check before the next
 * pair so a later beam/spell cannot get credited to a missed sword swing. */
static void ConfirmSwordHit(void) {
  if (!tick.victim) return;
  const uint16_t victim = tick.victim;
  tick.victim = 0;
  const uint16_t hp = Word(victim + kActRaiserActionObject_HitPoints);
  if (hp >= tick.victim_hp || !(Word(victim + kActRaiserActionObject_Flags) & 8)) return;
  const RumbleCue cue = hp ? kRumble_Strike : kRumble_Defeat;
  if (cue > tick.impact.cue) tick.impact = (RumbleImpact){cue, Side(victim)};
}

void ActRaiserRumble_AttackTest(uint16_t victim, uint16_t attacker) {
  if (!tick.ram || !ActRaiser_IsActionMapGroup(tick.group)) return;
  ConfirmSwordHit();
  /* Only the player slot carries the blade. Projectiles have their own slots. */
  if (attacker == kActRaiserWram_PlayerObject && Target(victim) &&
      !(Word(victim + kActRaiserActionObject_Flags) & 8)) {
    tick.victim = victim;
    tick.victim_hp = Word(victim + kActRaiserActionObject_HitPoints);
  }
}

void ActRaiserRumble_Contact(uint16_t source, uint16_t player) {
  if (tick.ram && ActRaiser_IsActionMapGroup(tick.group) &&
      player == kActRaiserWram_PlayerObject && Target(source))
    tick.contact_side = Side(source);
}

void ActRaiserRumble_Arrow(void) {
  if (tick.ram && ActRaiser_IsSimulationTown(tick.group, tick.map))
    tick.impact.cue = kRumble_Arrow;
}

static RumbleImpact TownImpact(void) {
  if (tick.ram[kActRaiserWram_AngelCurrentHp] < tick.hp)
    return (RumbleImpact){kRumble_AngelHurt, 0};
  if (!tick.miracle && Word(kActRaiserWram_SimUserMiracleActive)) {
    switch (Word(kActRaiserWram_SimMiracleKind)) {
      case 1: return (RumbleImpact){kRumble_Lightning, 0};
      case 4: return (RumbleImpact){kRumble_Quake, 0};
      case 2: case 3: case 5: return (RumbleImpact){kRumble_Miracle, 0};
    }
  }
  return tick.impact;
}

static RumbleImpact ActionImpact(void) {
  const int hp = tick.ram[kActRaiserWram_PlayerHp];
  if (hp < tick.hp) {
    const RumbleCue cue = !hp ? kRumble_Death :
        tick.hp - hp >= 3 ? kRumble_HeavyHurt : kRumble_Hurt;
    return (RumbleImpact){cue, tick.contact_side};
  }
  /* $9E17 increments $F9 after accepting a cast, including scroll casts.
   * $F8 only gates eligibility and can stay zero through the whole spell. */
  if (!tick.casting && tick.ram[kActRaiserWram_MagicCastTransition])
    return (RumbleImpact){kRumble_Cast, 0};
  ConfirmSwordHit();
  return tick.impact;
}

RumbleImpact ActRaiserRumble_End(void) {
  RumbleImpact result = {0};
  if (tick.ram && tick.group == tick.ram[kActRaiserWram_MapGroup] &&
      tick.map == tick.ram[kActRaiserWram_CurrentMap] &&
      !(tick.ram[kActRaiserWram_TransitionRequest] & kActRaiserTransitionRequestBit))
    result = ActRaiser_IsSimulationTown(tick.group, tick.map) ? TownImpact() : ActionImpact();
  tick.ram = NULL;
  return result;
}
