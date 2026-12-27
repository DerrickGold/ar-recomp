/* ActRaiser cheats and extras: the player and developer cheats
 * (ActRaiser_ApplyCheats), the magic cycle, and level warp.
 * Phase: game (main thread). */
#include "actraiser/actraiser_rtl_internal.h"
#include "app/runtime_log.h"
#include "actraiser/actraiser_death_heim_runtime.h"

/* Reload the selector-dependent part of the action OBJ atlas after a live
 * magic selection change. The native level-entry loader $02:BC9E copies 128
 * words from $06:A400 + (selector-1)*$80 to VRAM $2D40. Merely changing
 * $02AC during an action stage would therefore run the new spell with the old
 * spell's resident tiles and produce a misleading graphics failure. This
 * targeted host copy reproduces only that selector-dependent upload; the
 * common atlas and palettes remain untouched. */
static void ActRaiser_ReloadSelectedMagicTiles(uint8 selector) {
  if (selector < 1 || selector > 4) return;
  SrPpuStateSnapshot ppu;
  SrBorrowedU16Span vram = {.struct_size = sizeof(vram)};
  SrPpuVramWordPatch patches[0x80];
  if (!ActRaiser_QueryPpuState(&ppu) || !ActRaiser_RunnerApi() ||
      ActRaiser_RunnerApi()->struct_size < SNES_RUNNER_API_PPU_VRAM_PATCH_SIZE ||
      !ActRaiser_RunnerApi()->borrow_u16_memory ||
      !ActRaiser_RunnerApi()->compare_exchange_ppu_vram_words ||
      ActRaiser_RunnerApi()->borrow_u16_memory(
          ActRaiser_Runner(), SR_MEMORY_VRAM, &vram) != SR_RESULT_OK)
    return;
  uint16 source = (uint16)(0xA400 + (selector - 1) * 0x80);
  for (uint16 word = 0; word < 0x80; word++) {
    const uint16_t address = (uint16_t)(0x2D40 + word);
    patches[word] = (SrPpuVramWordPatch) {
      .word_address = address,
      .expected = vram.data[address],
      .replacement =
          cpu_read16(&g_cpu, 0x06, (uint16)(source + word * 2)),
    };
  }
  const SrPpuVramPatchRequest request = {
    .struct_size = sizeof(request),
    .flags = SR_PPU_VRAM_PATCH_ADDRESSES_SORTED,
    .lifetime_generation = ppu.lifetime_generation,
    .patches = patches,
    .patch_count = 0x80u,
  };
  (void)ActRaiser_RunnerApi()->compare_exchange_ppu_vram_words(ActRaiser_Runner(), &request);
}

static const char *const kActRaiserMagicNames[] = {
  "none", "Magical Fire", "Magical Stardust", "Magical Aura", "Magical Light"
};

uint8 ActRaiser_SelectedMagic(void) {
  uint8 selected = g_ram[kActRaiserWram_SelectedMagic];
  return selected <= 4 ? selected : 0;
}

/* Set by the host input thread's edge dispatch, consumed once per frame by
 * ActRaiser_ApplyMagicCycle. Both sides run on the main thread (the present
 * thread is the one that was split out), so a plain flag is sufficient and a
 * held key cannot queue a burst: it is cleared unconditionally on read. */
static bool s_magic_cycle_requested;

void ActRaiser_RequestMagicCycle(void) { s_magic_cycle_requested = true; }

/* $01:915D stores the equipped spell twice: its ID in $02AC and a
 * marker in bit 7 of the corresponding inventory slot. */
enum { kSpellEquipped = 0x80, kSpellIdMask = 0x7F };

static void MarkEquippedSpell(uint8 selected) {
  for (unsigned slot = 0; slot < 4; ++slot) {
    uint8 *entry = &g_ram[kActRaiserWram_MagicInventory + slot];
    *entry &= kSpellIdMask;
    if (selected && *entry == selected) {
      *entry |= kSpellEquipped;
      selected = 0;
    }
  }
}

/* Preserve earned slots in pickup order, filling holes or duplicates only.
 * The cycle itself follows canonical spell order regardless of slot order. */
static unsigned UnlockedSpells(bool unlock_all) {
  unsigned owned = 0, spare[4], count = 0;
  for (unsigned slot = 0; slot < 4; ++slot) {
    const uint8 id = g_ram[kActRaiserWram_MagicInventory + slot] & kSpellIdMask;
    if (id >= 1 && id <= 4 && !(owned & (1u << id)))
      owned |= 1u << id;
    else
      spare[count++] = slot;
  }
  if (unlock_all) {
    unsigned slot = 0;
    for (unsigned id = 1; id <= 4 && slot < count; ++id) {
      if (owned & (1u << id)) continue;
      g_ram[kActRaiserWram_MagicInventory + spare[slot++]] = (uint8)id;
      owned |= 1u << id;
    }
    MarkEquippedSpell(ActRaiser_SelectedMagic());
  }
  return owned;
}

static bool ActionGameplayActive(void) {
  return ActRaiser_IsActionMapGroup(g_ram[kActRaiserWram_MapGroup]) &&
         !g_ram[kActRaiserWram_ActionTimerStop] &&
         !(g_ram[kActRaiserWram_TransitionRequest] & kActRaiserTransitionRequestBit) &&
         g_ram[kActRaiserWram_PlayerHp] &&
         ActRaiser_PlayerControlHandler(ActRaiser_ReadWram16(kActRaiserWram_PlayerHandler));
}

static bool UsesSpellStack(void) {
  return g_ram[kActRaiserWram_ProfessionalMode] && ActRaiserRegional_InventoryView().enabled;
}

/* Debug aid: step the action-stage spell selection to the next spell the save
 * has unlocked. Armed by the "Cycle magic spell" cheat and triggered by the
 * kInputAction_MagicCycle binding (keyboard or pad) — it no longer reserves a
 * SNES button, so it cannot shadow L in normal play. */
static void ActRaiser_ApplyMagicCycle(void) {
  bool requested = s_magic_cycle_requested;
  s_magic_cycle_requested = false;

  if (!requested || !g_settings.cheat_magic_cycle) return;

  if (!ActionGameplayActive() || !ActRaiser_ReadWram16(kActRaiserWram_InputEnableMask) ||
      g_ram[kActRaiserWram_MagicCastState] || UsesSpellStack())
    return;
  const unsigned owned = UnlockedSpells(false);
  if (!owned) return;

  uint8 next = ActRaiser_SelectedMagic();
  do {
    next = (uint8)(next % 4 + 1);
  } while (!(owned & (1u << next)));

  g_ram[kActRaiserWram_SelectedMagic] = next;
  MarkEquippedSpell(next);
  ActRaiser_ReloadSelectedMagicTiles(next);
  RuntimeLog_Printf("[magic-cycle] selected %s\n", kActRaiserMagicNames[next]);
}

/* The native sword checks ($88C9, $9DD4) accept any nonzero value. Use
 * a distinct value so a real pickup ($80) or endgame grant ($FF) survives. */
enum { kTemporarySword = 1 };

void ActRaiser_FinishCheats(ActRaiserCheatFrame frame) {
  if (frame.granted_sword && g_ram[kActRaiserWram_RangedSwordFlag] == kTemporarySword)
    g_ram[kActRaiserWram_RangedSwordFlag] = 0;
  if (frame.granted_mp) {
    /* Ordinary scroll pickups increase the working count. Keep those gains,
     * but charge casts only to the temporary supply. */
    const int gain = g_ram[kActRaiserWram_WorkingMagicPoints] - frame.granted_mp;
    const int restored = frame.original_mp + (gain > 0 ? gain : 0);
    g_ram[kActRaiserWram_WorkingMagicPoints] = (uint8)(restored > 255 ? 255 : restored);
  }
}

/* Apply immediately before native logic runs. Release temporary equipment
 * at the matching yield, before the host can save or change settings. */
ActRaiserCheatFrame ActRaiser_ApplyCheats(void) {
  ActRaiserCheatFrame frame = {0};

  /* AR_PIN=<parcode>[,<parcode>...] — generic PAR/ZSNES cheat-code pinner
   * (2026-07-06). Each code is the standard 8-hex-digit PAR form BBAAAAVV
   * (bank $7E/$7F, 16-bit addr, byte value), applied every frame in EVERY
   * mode (unlike the mode-gated hand cheats below). Turns the whole
   * ./codes.txt catalogue (flamingspinach's 88 engineered codes — see
   * docs/actraiser-1/ram-map.md "Cheat-derived WRAM map") into ready-made debug cheats
   * AND address-mapping probes with zero per-cheat C. Example:
   *   AR_PIN=7E00210A,7E029901   (INF MP + HAVE FIRE — the §7.18 kit)
   * Bad tokens are reported once and skipped. Max 32 pins. */
  for (int i = 0; i < g_settings.pin_count; i++)
    g_ram[g_settings.pins[i].off] = g_settings.pins[i].val;

  /* All magic deliberately unlocks spells in the save-backed inventory.
   * The regional Action-only spell stack owns its own selection. */
  if (g_settings.cheat_all_magic && !UsesSpellStack())
    UnlockedSpells(true);

  /* AR_INF_SP=1: infinite sim-mode SP (miracle points). Self-calibrating: pins
   * current SP $0282/16 to max SP $0284/16 once max is known (vs the PAR code's
   * blunt $FF, which over-fills early-game maxima). */
  {
    if (g_settings.cheat_inf_sp &&
        ActRaiser_ReadWram16(kActRaiserWram_AngelMaximumSp)) {
      ActRaiser_WriteWram16(
          kActRaiserWram_AngelCurrentSp,
          ActRaiser_ReadWram16(kActRaiserWram_AngelMaximumSp));
    }
  }

  /* AR_ANGEL_HP=1: infinite sim-mode angel health. Self-calibrating: pins
   * current HP $0286 to max HP $0287 (the PAR code 7E028608 hardcodes 8, which
   * would UNDER-fill after level-ups raise the max). */
  if (g_settings.cheat_angel_hp &&
      g_ram[kActRaiserWram_AngelMaximumHp])
    g_ram[kActRaiserWram_AngelCurrentHp] =
        g_ram[kActRaiserWram_AngelMaximumHp];

  /* Live action-stage magic selection/asset reload for effect testing. Above
   * the action-stage gate so a request made outside an act is consumed and
   * discarded rather than queued until the next act loads; the handler
   * applies the gate itself. */
  ActRaiser_ApplyMagicCycle();

  static bool retro_pinned, granted_excess_hp;
  if (!ActRaiser_IsActionMapGroup(g_ram[kActRaiserWram_MapGroup])) {
    /* The simulation reuses the player slot. Never release a pin into it. */
    retro_pinned = false;
    granted_excess_hp = false;
    return frame;
  }

  /* $1E is the native maximum even if the cheat is enabled after a hit.
   * Once the boss stops the clock, leave HP to the clear and recovery
   * routines. The next stage clears $E8 without changing the user's setting. */
  const bool stage_clear = g_ram[kActRaiserWram_ActionTimerStop] != 0;
  const int hp = g_settings.cheat_inf_hp;
  const uint8 max_hp = g_ram[kActRaiserWram_PlayerMaximumHp];
  if (hp > 0 && !stage_clear) {
    const uint8 target = hp == 1 ? max_hp : (uint8)hp;
    if (target) g_ram[kActRaiserWram_PlayerHp] = target;
  } else if ((granted_excess_hp || hp > 0) && max_hp &&
             g_ram[kActRaiserWram_PlayerHp] > max_hp) {
    /* $A2B5 waits for equality. Drop only excess HP on disable or clear,
     * even when a hit has reduced the previous fixed value. */
    g_ram[kActRaiserWram_PlayerHp] = max_hp;
  }
  granted_excess_hp = !stage_clear && hp > 1 && hp > max_hp;

  const bool playing = ActionGameplayActive();
  if (playing && g_settings.cheat_ranged_sword && !g_ram[kActRaiserWram_RangedSwordFlag]) {
    frame.granted_sword = true;
    g_ram[kActRaiserWram_RangedSwordFlag] = kTemporarySword;
  }
  if (playing && g_settings.cheat_inf_mp && !UsesSpellStack()) {
    frame.original_mp = g_ram[kActRaiserWram_WorkingMagicPoints];
    frame.granted_mp = g_settings.cheat_inf_mp == 1 ? 10 : (uint8)g_settings.cheat_inf_mp;
    g_ram[kActRaiserWram_WorkingMagicPoints] = frame.granted_mp;
  }

  /* The ordinary clock ($02:BC82) ticks when its frame divider underflows.
   * Boss defeat stops that clock via $E8. The clear sequence ($00:A20D)
   * then spends $E6/$E7 directly, one unit of time per score award. */
  if (g_settings.cheat_freeze_timer && !stage_clear)
    g_ram[kActRaiserWram_ActionTimerDivider] = kActRaiserActionTimerInitialDivider;

  /* AR_MOONJUMP=1: hold the game's jump button (SNES B) to FLY UP. We move the player
   * Y-POSITION ($08A4, +$04) directly rather than the Y-velocity ($08A8, +$08) —
   * object fields are polymorphic by state, so $08A8 is "Y-velocity" only in the
   * AIR state; while grounded it means something else (writing it there didn't
   * launch and leaked into other movement). Position is always position, so
   * decrementing $08A4 (screen-Y grows downward, so −Y = up) is a reliable
   * state-independent fly. AR_MOONJUMP_SPEED sets up-speed in pixels/frame
   * (default 6). The trigger follows the game's fixed jump mapping instead of
   * exposing a second, potentially contradictory cheat binding. */
  {
    enum { kActRaiserJoypadJump = 0x8000 };  /* auto-joypad SNES B bit */
    if (g_settings.cheat_moonjump && playing && !g_ram[kActRaiserWram_MagicCastState] &&
        (ActRaiser_ReadWram16(kActRaiserWram_InputEnableMask) & kActRaiserJoypadJump)) {
      SrInputStateSnapshot input;
      uint16 buttons = ActRaiser_QueryInputState(&input)
          ? input.auto_joypad[0] : 0u;
      if (buttons & kActRaiserJoypadJump) {
        uint16 player_y =
            ActRaiser_ReadWram16(kActRaiserWram_PlayerPositionY);
        player_y = (uint16)(player_y - g_settings.cheat_moonjump_speed);
        ActRaiser_WriteWram16(kActRaiserWram_PlayerPositionY, player_y);
      }
    }
  }

  const int mode = g_settings.cheat_no_knockback;
  if (mode == kNoKnockback_Retro) {
    /* Preserve the old pin and its magic exception. The cast gate at
     * $00:9DE1 rejects $2000, so lift it only while a cast can start. */
    const bool cast_imminent =
        (g_ram[kActRaiserWram_InputHeldHigh] & 0xC0) != 0 &&
        g_ram[kActRaiserWram_MagicCastState] == 0 &&
        (g_ram[kActRaiserWram_SelectedMagic] != 0 || UsesSpellStack()) &&
        g_ram[kActRaiserWram_WorkingMagicPoints] != 0;
    ActRaiser_WriteWram16(kActRaiserWram_PlayerInvulnerabilityTimer, 0xFF);
    if (cast_imminent)
      g_ram[kActRaiserWram_PlayerFlags + 1] &= (uint8)~kActRaiserPlayerFlag_InvulnerableHighByte;
    else
      g_ram[kActRaiserWram_PlayerFlags + 1] |= kActRaiserPlayerFlag_InvulnerableHighByte;
    retro_pinned = true;
    return frame;
  }
  if (retro_pinned) {
    retro_pinned = false;
    ActRaiser_WriteWram16(kActRaiserWram_PlayerInvulnerabilityTimer, 0);
    g_ram[kActRaiserWram_PlayerFlags + 1] &= (uint8)~kActRaiserPlayerFlag_InvulnerableHighByte;
  }

  /* After player control, enemy contact ($8970) and terrain ($8C12) debit
   * HP and set Hurt for the next player update. Consume only a surviving
   * hit before $9D4F diverts to recoil. Keep the current movement, attack
   * and animation, and let $9D7B count down the usual protection once.
   * Zero HP and time expiry still take the native death path. */
  if (mode == kNoKnockback_On && g_ram[kActRaiserWram_PlayerHp] &&
      (g_ram[kActRaiserWram_PlayerFlags] & kActRaiserPlayerFlag_Hurt)) {
    g_ram[kActRaiserWram_PlayerFlags] &= (uint8)~kActRaiserPlayerFlag_Hurt;
    g_ram[kActRaiserWram_PlayerFlags + 1] |= kActRaiserPlayerFlag_InvulnerableHighByte;
    ActRaiser_WriteWram16(kActRaiserWram_PlayerInvulnerabilityTimer,
                         kActRaiserPlayerHitProtectionTicks);
    ActRaiser_RequestPlayerHit();
  }
  return frame;
}

/* Level-warp: stage the game's OWN sim->act transition to a chosen region/map,
 * bypassing the (broken) sim-mode UI. The intro/overworld stages an act entry by
 * writing the transition-DEST vars + a request flag, which the transition
 * processor then consumes (full fade + level-load + mode switch). Observed entry
 * into Fillmore act 1: $1B=01 (-> $18 region), $1A=01 (-> $19 act), $FB|=0x80
 * (request). We replicate that. Best triggered from a transition-capable state
 * (the intro, $18==00, which WORKS — unlike the post-act sim cascade). Hooked to
 * the Warp action in runtime_settings.c, using AR_WARP=<region_hex><map_hex>. The map
 * byte is written directly to $19 and is not a uniform act number. */
void ActRaiser_Warp(unsigned region, unsigned map) {
  ActRaiserDeathHeim_Reset();
  uint8 source_map_group = g_ram[kActRaiserWram_MapGroup];
  uint8 source_map = g_ram[kActRaiserWram_CurrentMap];
  g_ram[kActRaiserWram_DestinationMapGroup] = (uint8)region;
  g_ram[kActRaiserWram_DestinationMap] = (uint8)map;
  g_ram[kActRaiserWram_TransitionRequest] |= kActRaiserTransitionRequestBit;
  RuntimeLog_Printf("[warp] from $18=$%02X $19=$%02X staged region=$%02X "
          "map=$%02X ($1B/$1A/$FB set); transition processor should pick it up.\n",
          source_map_group, source_map, region & 0xFF, map & 0xFF);
  if (ActRaiser_IsActionMapGroup(source_map_group)) {
    RuntimeLog_Printf("[warp] WARNING: action->action is not a naturally observed "
            "transition; inherited timing/object state may affect fidelity.\n");
  }
}
