#include "app/input_map.h"
#include "app/runtime_log.h"
#include "actraiser/actraiser_angel_input.h"
#include "host/gamepad_poll.h"

#include <stddef.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(kInputClass_Count == kSettingsInputClasses,
               "settings.h input class count out of sync");
_Static_assert(kInputAction_Count == kSettingsInputActions,
               "settings.h input action count out of sync");
_Static_assert(kInputAction_Count <= sizeof(uint32) * CHAR_BIT,
               "input held-state masks require one bit per action");

/* --- Device registry ------------------------------------------------------ */

enum {
  kMaxGamepads = 8,
  kValveUsbVendorId = 0x28DE,
  kSteamDeckUsbProductId = 0x1205,
};

typedef struct {
  SDL_JoystickID id;
  SDL_Gamepad *pad;
  char name[64];
  int16_t stick_axes[SDL_GAMEPAD_AXIS_RIGHTY + 1];
  bool has_left_stick, has_right_stick;
  bool rumble, trigger_rumble;
} GamepadSlot;

static GamepadSlot s_pads[kMaxGamepads];
static int s_pad_count;
static bool s_steam_deck_detected;
static InputClass s_hint_class = kInputClass_Keyboard;
static SDL_AtomicInt s_gamepad_event;
static bool s_watching_gamepads;
static _Thread_local struct {
  SDL_JoystickID id;
  int event, left_deadzone, right_deadzone;
  bool active;
} s_physical_activity;

static bool SDLCALL TrackGamepadActivity(void *context, SDL_Event *event) {
  (void)context;
  switch (event->type) {
    case SDL_EVENT_GAMEPAD_ADDED:
    case SDL_EVENT_GAMEPAD_REMOVED:
    case SDL_EVENT_GAMEPAD_REMAPPED:
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
      SDL_AddAtomicInt(&s_gamepad_event, 1);
      break;
  }
  return true;
}

/* Held state, tracked per source so the device-mode row can gate them
 * independently without either source clobbering the other's bits. */
static uint32 s_key_bits;
static uint32 s_pad_bits;
static uint32 s_stick_bits;   /* left stick emulating the D-pad */

/* Raw held state, needed by the POLLED analog camera actions: those are read
 * once per host iteration rather than dispatched from an event, so the last
 * known position of every control has to be retained. */
static bool s_key_down[SDL_SCANCODE_COUNT];
static bool s_pad_button_down[SDL_GAMEPAD_BUTTON_COUNT];
static int s_pad_axis_value[SDL_GAMEPAD_AXIS_COUNT];
static uint32 s_host_axis_held;
static uint32 s_menu_axis_held;
/* Press-edge memory for keyboard-bound edge host actions; SDL auto-repeat
 * would otherwise re-fire them for as long as the key is down. Kept separate
 * from s_host_axis_held so it never feeds InputMap_GamepadIsActive. */
static uint32 s_host_key_held;

static InputMapActionFn s_action_handler;
static bool s_angel_controls_active;
static bool s_twin_stick_active;
static uint8_t s_shot_held, s_shot_direction;
static const uint32 kDirectionButtons = (1u << kInputAction_Up) |
    (1u << kInputAction_Down) | (1u << kInputAction_Left) | (1u << kInputAction_Right);

void InputMap_SetAngelControlsActive(bool active) { s_angel_controls_active = active; }

void InputMap_SetTwinStickActive(bool active) { s_twin_stick_active = active; }

/* SNES buttons in `klass` whose control is also a shoot binding. */
static uint32 TwinStickMask(InputClass klass) {
  if (!s_twin_stick_active) return 0;
  uint32 mask = 0;
  for (int shoot = kInputAction_ShootUp; shoot <= kInputAction_ShootLeft; ++shoot) {
    const uint32 binding = g_settings.input_bind[klass][shoot];
    if (!binding) continue;
    for (int a = 0; a < kInputAction_PadCount; ++a)
      if (g_settings.input_bind[klass][a] == binding) mask |= 1u << a;
  }
  return mask;
}

static bool AnalogAngelActive(void) {
  return s_angel_controls_active && g_settings.input_analog_angel;
}

int InputMap_GamepadCount(void) { return s_pad_count; }

InputDeviceMode InputMap_DeviceMode(void) {
  if (g_settings.input_device == kInputDevice_Auto && s_steam_deck_detected)
    return kInputDevice_Gamepad;
  return (InputDeviceMode)g_settings.input_device;
}

static void MarkSteamDeckDetected(void) {
  if (s_steam_deck_detected) return;
  s_steam_deck_detected = true;
  RuntimeLog_Printf("[input] Steam Deck detected; Auto uses gamepad input\n");
}

static bool IsSteamDeckHardware(void) {
#ifdef __linux__
  /* The SteamOS controller updater uses these board identities for LCD/OLED.
   * Read hardware rather than a Steam launch variable so desktop launches and
   * Steam's virtual Xbox-style gamepad receive the same policy. */
  const char *const paths[] = {
      "/sys/class/dmi/id/board_vendor",
      "/sys/class/dmi/id/board_name",
  };
  char identity[2][64];
  for (int i = 0; i < 2; ++i) {
    FILE *file = fopen(paths[i], "r");
    if (!file) return false;
    const bool read = fgets(identity[i], sizeof(identity[i]), file) != NULL;
    fclose(file);
    if (!read) return false;
    identity[i][strcspn(identity[i], "\r\n")] = 0;
  }
  return !strcmp(identity[0], "Valve") &&
         (!strcmp(identity[1], "Jupiter") || !strcmp(identity[1], "Galileo"));
#else
  return false;
#endif
}

const char *InputMap_GamepadName(int slot) {
  if (slot < 0 || slot >= s_pad_count) return "";
  return s_pads[slot].name;
}

static int SlotForJoystick(SDL_JoystickID id) {
  for (int i = 0; i < s_pad_count; i++)
    if (s_pads[i].id == id) return i;
  return -1;
}

/* The saved slot is 1-based. Zero and disconnected slots use the first pad. */
static GamepadSlot *SelectedGamepad(void) {
  if (!s_pad_count) return NULL;
  int selected = g_settings.input_gamepad_slot;
  if (selected <= 0 || selected > s_pad_count) return &s_pads[0];
  return &s_pads[selected - 1];
}

/* SDL's body motors are low/high frequency, not left/right. Only the
 * independently addressable triggers get a spatial bias. */
typedef struct {
  uint8_t low, high, trigger;
  uint16_t ms;
} RumblePulse;

/* Let the grip motors reach speed after the trigger-to-grip transfer. */
enum {
  kBowTransferMs = 48, kBowGripMs = 120, kBowReleaseMs = kBowTransferMs + kBowGripMs,
  kBowLow = 45, kBowHigh = 82,
};

static const RumblePulse kRumblePulses[kRumble_Count] = {
  [kRumble_Arrow]     = {kBowLow, kBowHigh, 0, kBowGripMs},
  [kRumble_Miracle]   = { 28,  25,  0, 100},
  [kRumble_Strike]    = { 29,  65, 25,  55},
  [kRumble_Defeat]    = { 50,  76, 32,  80},
  [kRumble_Cast]      = { 52,  65,  0, 150},
  [kRumble_Lightning] = { 57,  95,  0, 110},
  [kRumble_Quake]     = { 92,  32,  0, 290},
  [kRumble_Hurt]      = { 74,  65, 35, 140},
  [kRumble_HeavyHurt] = { 95,  80, 45, 200},
  [kRumble_Death]     = {100,  85, 48, 300},
};

/* Release the string at the fingertips, then transfer the pulse to the
 * grips. Each stage lasts until the next offset, with a common stop time
 * so a late frame can skip ahead without stretching the effect. */
static const struct {
  unsigned offset;
  uint8_t low, high, trigger;
} kBowRelease[] = {
  { 0,  0,  0, 40},
  {24, 24, 44, 20},
  {kBowTransferMs, kBowLow, kBowHigh, 0},
};

static SDL_JoystickID s_last_pad_input;
static struct {
  SDL_JoystickID id;
  RumbleCue cue;
  Uint64 until;
  bool triggers;
  unsigned bow_stage;
} s_rumble;

static void StopRumble(void) {
  if (!s_rumble.id) return;
  const int slot = SlotForJoystick(s_rumble.id);
  if (slot >= 0 && SDL_GetTicks() < s_rumble.until) {
    if (s_pads[slot].rumble) SDL_RumbleGamepad(s_pads[slot].pad, 0, 0, 0);
    if (s_rumble.triggers) SDL_RumbleGamepadTriggers(s_pads[slot].pad, 0, 0, 0);
  }
  s_rumble.id = 0;
}

static Uint16 MotorLevel(int percent) {
  return (Uint16)(UINT16_MAX * percent * g_settings.input_rumble_strength / 10000);
}

static void ApplyRumble(GamepadSlot *pad, RumblePulse pulse, int side) {
  if (pad->rumble)
    SDL_RumbleGamepad(pad->pad, MotorLevel(pulse.low), MotorLevel(pulse.high), pulse.ms);
  if (pad->trigger_rumble && (pulse.trigger || s_rumble.triggers)) {
    const Uint16 level = MotorLevel(pulse.trigger);
    SDL_RumbleGamepadTriggers(pad->pad, side > 0 ? level / 2 : level,
        side < 0 ? level / 2 : level, pulse.ms);
  }
  s_rumble.triggers = pad->trigger_rumble && pulse.trigger;
}

static void UpdateBowRelease(GamepadSlot *pad, Uint64 now) {
  const unsigned remaining = (unsigned)(s_rumble.until - now);
  const unsigned elapsed = kBowReleaseMs - remaining;
  unsigned stage = 0;
  while (stage + 1 < SDL_arraysize(kBowRelease) && elapsed >= kBowRelease[stage + 1].offset)
    ++stage;
  if (stage == s_rumble.bow_stage) return;
  s_rumble.bow_stage = stage;
  ApplyRumble(pad, (RumblePulse){kBowRelease[stage].low, kBowRelease[stage].high,
      kBowRelease[stage].trigger, (uint16_t)remaining}, 0);
}

bool InputMap_UpdateRumble(bool playing, RumbleImpact impact, Uint64 now) {
  GamepadSlot *pad = SelectedGamepad();
  const InputDeviceMode mode = InputMap_DeviceMode();
  if (!playing || !g_settings.input_rumble || g_settings.input_rumble_strength <= 0 ||
      !pad || (!pad->rumble && !pad->trigger_rumble) || mode == kInputDevice_Keyboard ||
      (mode == kInputDevice_Auto && s_last_pad_input != pad->id)) {
    StopRumble();
    return false;
  }
  if (s_rumble.id && s_rumble.id != pad->id) StopRumble();
  const bool active = s_rumble.id && now < s_rumble.until;
  const bool phased = pad->rumble && pad->trigger_rumble;
  if (impact.cue <= kRumble_None || impact.cue >= kRumble_Count) {
    if (active && phased && s_rumble.cue == kRumble_Arrow) UpdateBowRelease(pad, now);
    return true;
  }
  // A fresh shot can restart the release. Stronger cues still take priority.
  if (active && impact.cue <= s_rumble.cue &&
      !(impact.cue == kRumble_Arrow && s_rumble.cue == kRumble_Arrow)) return true;
  s_rumble.id = pad->id;
  s_rumble.cue = impact.cue;
  if (impact.cue == kRumble_Arrow && phased) {
    s_rumble.until = now + kBowReleaseMs;
    s_rumble.bow_stage = SDL_arraysize(kBowRelease);
    UpdateBowRelease(pad, now);
  } else {
    RumblePulse pulse = kRumblePulses[impact.cue];
    if (impact.cue == kRumble_Arrow && !pad->rumble)
      pulse = (RumblePulse){0, 0, kBowRelease[0].trigger, 64};
    s_rumble.until = now + pulse.ms;
    ApplyRumble(pad, pulse, impact.side);
  }
  return true;
}

static bool JoystickIsSelected(SDL_JoystickID id) {
  const GamepadSlot *pad = SelectedGamepad();
  return pad && pad->id == id;
}

static void AddGamepad(SDL_JoystickID id) {
  if (SlotForJoystick(id) >= 0) return;
  if (s_pad_count >= kMaxGamepads) return;
  SDL_Gamepad *pad = SDL_OpenGamepad(id);
  if (!pad) {
    RuntimeLog_Printf("[input] could not open gamepad %u: %s\n", (unsigned)id, SDL_GetError());
    return;
  }
  GamepadSlot *slot = &s_pads[s_pad_count++];
  slot->id = id;
  slot->pad = pad;
  const SDL_PropertiesID props = SDL_GetGamepadProperties(pad);
  slot->rumble = SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false);
  slot->trigger_rumble = SDL_GetBooleanProperty(props,
      SDL_PROP_GAMEPAD_CAP_TRIGGER_RUMBLE_BOOLEAN, false);
  /* Native SDL access also identifies the Deck when DMI is unavailable.
   * Steam Virtual Gamepad's ID is shared with desktop PCs and is not evidence
   * of Deck hardware. */
  if (SDL_GetGamepadVendor(pad) == kValveUsbVendorId &&
      SDL_GetGamepadProduct(pad) == kSteamDeckUsbProductId)
    MarkSteamDeckDetected();
  const char *name = SDL_GetGamepadName(pad);
  snprintf(slot->name, sizeof(slot->name), "%s", name ? name : "Gamepad");
  slot->has_left_stick = SDL_GamepadHasAxis(pad, SDL_GAMEPAD_AXIS_LEFTX) &&
                         SDL_GamepadHasAxis(pad, SDL_GAMEPAD_AXIS_LEFTY);
  slot->has_right_stick = SDL_GamepadHasAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX) &&
                          SDL_GamepadHasAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY);
  for (int axis = SDL_GAMEPAD_AXIS_LEFTX; axis <= SDL_GAMEPAD_AXIS_RIGHTY; ++axis)
    slot->stick_axes[axis] = SDL_GetGamepadAxis(pad, (SDL_GamepadAxis)axis);
  RuntimeLog_Printf("[input] gamepad %d connected: %s\n", s_pad_count, slot->name);
}

void InputMap_ObserveStickMotion(const SDL_Event *event) {
  if (!event || event->type != SDL_EVENT_GAMEPAD_AXIS_MOTION ||
      event->gaxis.axis > SDL_GAMEPAD_AXIS_RIGHTY) return;
  GamepadSlot *pad = SelectedGamepad();
  if (!pad) return;
  if (pad->id != event->gaxis.which) {
    const int slot = SlotForJoystick(event->gaxis.which);
    if (slot < 0) return;
    pad = &s_pads[slot];
  }
  pad->stick_axes[event->gaxis.axis] = event->gaxis.value;
}

static void RemoveGamepad(SDL_JoystickID id) {
  int slot = SlotForJoystick(id);
  if (slot < 0) return;
  RuntimeLog_Printf("[input] gamepad %d disconnected: %s\n",
          slot + 1, s_pads[slot].name);
  if (id == s_rumble.id) StopRumble();
  if (id == s_last_pad_input) s_last_pad_input = 0;
  SDL_CloseGamepad(s_pads[slot].pad);
  for (int i = slot; i + 1 < s_pad_count; i++) s_pads[i] = s_pads[i + 1];
  s_pad_count--;
  memset(&s_pads[s_pad_count], 0, sizeof(s_pads[s_pad_count]));
  /* A pad going away must not leave its bits — or a deflected stick — stuck. */
  s_pad_bits = 0;
  s_stick_bits = 0;
  s_host_axis_held = 0;
  s_menu_axis_held = 0;
  memset(s_pad_button_down, 0, sizeof(s_pad_button_down));
  memset(s_pad_axis_value, 0, sizeof(s_pad_axis_value));
}

void InputMap_SetActionHandler(InputMapActionFn handler) {
  s_action_handler = handler;
}

InputMapActionFn InputMap_GetActionHandler(void) { return s_action_handler; }

void InputMap_Init(void) {
  s_angel_controls_active = false;
  s_steam_deck_detected = false;
  SDL_AddAtomicInt(&s_gamepad_event, 1);
  if (!s_watching_gamepads)
    s_watching_gamepads = SDL_AddEventWatch(TrackGamepadActivity, NULL);
  if (IsSteamDeckHardware()) MarkSteamDeckDetected();
  /* The Steam Deck's built-in gamepad is driven by SDL's HIDAPI Steam Deck
   * driver, which is enabled by the default HIDAPI joystick hint, so a
   * desktop-mode launch already sees its sticks/D-pad/face buttons with no
   * extra hint. A prior SDL_SetHint for the HIDAPI *Steam* driver was removed:
   * that hint governs Bluetooth Steam Controllers, not the Deck's built-in
   * pad, and it was set after SDL_Init(SDL_INIT_GAMEPAD) — too late anyway. */

  /* Optional community mapping database for pads SDL does not know about.
   * Absent by default; a missing file is not an error. */
  static const char *const kMappingFiles[] = {
    "gamecontrollerdb.txt", "assets/gamecontrollerdb.txt",
  };
  for (int i = 0; i < (int)(sizeof(kMappingFiles) / sizeof(kMappingFiles[0]));
       i++) {
    int added = SDL_AddGamepadMappingsFromFile(kMappingFiles[i]);
    if (added > 0) {
      RuntimeLog_Printf("[input] %d gamepad mappings from %s\n",
              added, kMappingFiles[i]);
      break;
    }
  }
  SDL_ClearError();

  int count = 0;
  SDL_JoystickID *ids = SDL_GetGamepads(&count);
  if (ids) {
    for (int i = 0; i < count; i++) AddGamepad(ids[i]);
    SDL_free(ids);
  }
  if (!s_pad_count)
    RuntimeLog_Printf("[input] no gamepad connected; keyboard bindings active\n");
  const char *poll_option = getenv("AR_GAMEPAD_POLL_THREAD");
  /* Linux HID feature reports can stall SDL's main-thread event pump. Keep
   * other platforms on their established device path until physical-device
   * testing there; the portable worker remains available for validation. */
  bool use_poll_thread = false;
#if defined(SDL_PLATFORM_LINUX)
  use_poll_thread = true;
#endif
  if (poll_option) use_poll_thread = strcmp(poll_option, "0") != 0;
  if (use_poll_thread) {
    RuntimeLog_Printf("[input] gamepad polling worker %s\n",
            HostGamepadPoll_Init() ? "enabled" : "unavailable; using event pump");
  }
}

void InputMap_Shutdown(void) {
  StopRumble();
  s_last_pad_input = 0;
  s_angel_controls_active = false;
  if (s_watching_gamepads) {
    SDL_RemoveEventWatch(TrackGamepadActivity, NULL);
    s_watching_gamepads = false;
  }
  HostGamepadPoll_Shutdown();
  for (int i = 0; i < s_pad_count; i++) SDL_CloseGamepad(s_pads[i].pad);
  s_pad_count = 0;
  s_steam_deck_detected = false;
  s_hint_class = kInputClass_Keyboard;
  memset(s_pads, 0, sizeof(s_pads));
  InputMap_Clear();
}

/* --- Defaults ------------------------------------------------------------- */

static const struct {
  const char *label;
  int key;        /* SDL_Scancode */
  int pad_kind;   /* kInputBind_* */
  int pad_code;
} kDefaults[kInputAction_Count] = {
  /* Preserve the original keyboard bindings when no settings.ini is present,
   * so existing players keep their familiar controls. */
  [kInputAction_B]      = { "B jump/confirm", SDL_SCANCODE_Z,
                            kInputBind_PadButton, SDL_GAMEPAD_BUTTON_SOUTH },
  [kInputAction_Y]      = { "Y attack", SDL_SCANCODE_A,
                            kInputBind_PadButton, SDL_GAMEPAD_BUTTON_WEST },
  [kInputAction_Select] = { "Select", SDL_SCANCODE_RSHIFT,
                            kInputBind_PadButton, SDL_GAMEPAD_BUTTON_BACK },
  [kInputAction_Start]  = { "Start", SDL_SCANCODE_RETURN,
                            kInputBind_PadButton, SDL_GAMEPAD_BUTTON_START },
  [kInputAction_Up]     = { "Up", SDL_SCANCODE_UP,
                            kInputBind_PadButton, SDL_GAMEPAD_BUTTON_DPAD_UP },
  [kInputAction_Down]   = { "Down", SDL_SCANCODE_DOWN,
                            kInputBind_PadButton, SDL_GAMEPAD_BUTTON_DPAD_DOWN },
  [kInputAction_Left]   = { "Left", SDL_SCANCODE_LEFT,
                            kInputBind_PadButton, SDL_GAMEPAD_BUTTON_DPAD_LEFT },
  [kInputAction_Right]  = { "Right", SDL_SCANCODE_RIGHT,
                            kInputBind_PadButton, SDL_GAMEPAD_BUTTON_DPAD_RIGHT },
  [kInputAction_A]      = { "A cancel", SDL_SCANCODE_X,
                            kInputBind_PadButton, SDL_GAMEPAD_BUTTON_EAST },
  [kInputAction_X]      = { "X magic", SDL_SCANCODE_S,
                            kInputBind_PadButton, SDL_GAMEPAD_BUTTON_NORTH },
  [kInputAction_L]      = { "L", SDL_SCANCODE_Q, kInputBind_PadButton,
                            SDL_GAMEPAD_BUTTON_LEFT_SHOULDER },
  [kInputAction_R]      = { "R", SDL_SCANCODE_W, kInputBind_PadButton,
                            SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER },

  /* Host actions: gamepad only. L3 is the default menu key because it is the
   * one control every Deck/Xbox/DualSense pad has that ActRaiser itself never
   * uses, and the Deck's Steam button is owned by Steam. */
  [kInputAction_Menu]      = { "Open settings menu", 0, kInputBind_PadButton,
                               SDL_GAMEPAD_BUTTON_LEFT_STICK },
  /* R3 recentres the camera, the near-universal convention for a right-stick
   * click. Pause has no pad default on purpose: every remaining button is
   * spoken for, the keyboard still has P, and the menu carries a Pause row. */
  [kInputAction_CamReset]  = { "Reset camera", 0, kInputBind_PadButton,
                               SDL_GAMEPAD_BUTTON_RIGHT_STICK },
  [kInputAction_Pause]     = { "Pause emulation", 0, kInputBind_None, 0 },
  [kInputAction_Turbo]     = { "Fast forward", 0, kInputBind_None, 0 },
  [kInputAction_SaveState] = { "Debug snapshot", 0, kInputBind_None, 0 },
  [kInputAction_LoadState] = { "Load state", 0, kInputBind_None, 0 },
  /* M is free of every hard-wired hotkey and every default pad-action key.
   * No pad default: the cheat must not ride a button a normal session
   * presses, and every remaining pad button is already spoken for. */
  [kInputAction_MagicCycle] = { "Cycle magic spell", SDL_SCANCODE_M,
                                kInputBind_None, 0 },
  [kInputAction_RenderCompare] = { "Compare authentic rendering", 0,
                                   kInputBind_None, 0 },
  [kInputAction_SimDescribe] = { "Describe menu item", SDL_SCANCODE_S,
                                 kInputBind_PadButton, SDL_GAMEPAD_BUTTON_NORTH },

  /* Right stick orbits, triggers zoom — the layout any 3D game trains for.
   * The keyboard column is left unbound: the desktop path is the mouse
   * (right-drag orbits, wheel zooms), and claiming letter keys here would
   * collide with the diorama's existing hotkeys. */
  [kInputAction_CamYawLeft]   = { "Camera yaw left", 0, kInputBind_PadAxis,
                                  SDL_GAMEPAD_AXIS_RIGHTX },
  [kInputAction_CamYawRight]  = { "Camera yaw right", 0, kInputBind_PadAxis,
                                  SDL_GAMEPAD_AXIS_RIGHTX },
  [kInputAction_CamPitchUp]   = { "Camera pitch up", 0, kInputBind_PadAxis,
                                  SDL_GAMEPAD_AXIS_RIGHTY },
  [kInputAction_CamPitchDown] = { "Camera pitch down", 0, kInputBind_PadAxis,
                                  SDL_GAMEPAD_AXIS_RIGHTY },
  [kInputAction_CamZoomIn]    = { "Camera zoom in", 0, kInputBind_PadAxis,
                                  SDL_GAMEPAD_AXIS_RIGHT_TRIGGER },
  [kInputAction_CamZoomOut]   = { "Camera zoom out", 0, kInputBind_PadAxis,
                                  SDL_GAMEPAD_AXIS_LEFT_TRIGGER },
  /* Explicit opt-in: the right stick keeps orbiting the camera until the
   * player binds these, which takes the matching camera directions. */
  [kInputAction_ShootUp]    = { "Shoot up", 0, kInputBind_None, 0 },
  [kInputAction_ShootRight] = { "Shoot right", 0, kInputBind_None, 0 },
  [kInputAction_ShootDown]  = { "Shoot down", 0, kInputBind_None, 0 },
  [kInputAction_ShootLeft]  = { "Shoot left", 0, kInputBind_None, 0 },
};

/* The four stick-orbit defaults share an axis and differ only in sign, which
 * the kDefaults table has no room for. */
static bool DefaultBindingIsNegative(InputAction action) {
  return action == kInputAction_CamYawLeft ||
         action == kInputAction_CamPitchUp;
}

const char *InputMap_ActionLabel(InputAction action) {
  if (action < 0 || action >= kInputAction_Count) return "";
  return kDefaults[action].label;
}

uint32 InputMap_DefaultBinding(InputAction action, InputClass klass) {
  if (action < 0 || action >= kInputAction_Count) return 0;
  if (klass == kInputClass_Keyboard) {
    int key = kDefaults[action].key;
    return key ? INPUT_BIND_MAKE(kInputBind_Key, key, false) : 0;
  }
  int kind = kDefaults[action].pad_kind;
  return kind ? INPUT_BIND_MAKE(kind, kDefaults[action].pad_code,
                                DefaultBindingIsNegative(action)) : 0;
}

/* --- Naming --------------------------------------------------------------- */

/* SDL's own button strings are lowercase wire names ("a", "dpup"); these are
 * what the menu shows AND what lands in settings.ini, so they are spelled the
 * way a player would describe the button. Parsing accepts either.
 *
 * No digits: the ROM font renders '1' as a slanted stroke, so "L1" reads as
 * "L/" on the menu row. They are also kept short — the row label gives up
 * characters to the value column, and a long value truncates the label. */
static const char *const kPadButtonNames[SDL_GAMEPAD_BUTTON_COUNT] = {
  [SDL_GAMEPAD_BUTTON_SOUTH] = "A / south",
  [SDL_GAMEPAD_BUTTON_EAST] = "B / east",
  [SDL_GAMEPAD_BUTTON_WEST] = "X / west",
  [SDL_GAMEPAD_BUTTON_NORTH] = "Y / north",
  [SDL_GAMEPAD_BUTTON_BACK] = "View",
  [SDL_GAMEPAD_BUTTON_GUIDE] = "Guide",
  [SDL_GAMEPAD_BUTTON_START] = "Menu",
  [SDL_GAMEPAD_BUTTON_LEFT_STICK] = "L Stick In",
  [SDL_GAMEPAD_BUTTON_RIGHT_STICK] = "R Stick In",
  [SDL_GAMEPAD_BUTTON_LEFT_SHOULDER] = "L Bumper",
  [SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER] = "R Bumper",
  [SDL_GAMEPAD_BUTTON_DPAD_UP] = "D-Pad Up",
  [SDL_GAMEPAD_BUTTON_DPAD_DOWN] = "D-Pad Down",
  [SDL_GAMEPAD_BUTTON_DPAD_LEFT] = "D-Pad Left",
  [SDL_GAMEPAD_BUTTON_DPAD_RIGHT] = "D-Pad Right",
  [SDL_GAMEPAD_BUTTON_MISC1] = "Misc1",
  [SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1] = "R Paddle",
  [SDL_GAMEPAD_BUTTON_LEFT_PADDLE1] = "L Paddle",
  [SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2] = "R Paddle B",
  [SDL_GAMEPAD_BUTTON_LEFT_PADDLE2] = "L Paddle B",
  [SDL_GAMEPAD_BUTTON_TOUCHPAD] = "Touchpad",
};

/* Stick axes are named by DIRECTION rather than "axis + sign": the ROM font
 * has no '+' glyph (it renders as a double quote), and "R-Stick Up" is what a
 * player would say anyway. Triggers travel one way only, so they carry no
 * direction word. This is both the menu text and the settings.ini text. */
static const struct {
  const char *name;
  int axis;
  bool negative;
} kPadAxisDirections[] = {
  { "L-Stick Left",  SDL_GAMEPAD_AXIS_LEFTX,  true  },
  { "L-Stick Right", SDL_GAMEPAD_AXIS_LEFTX,  false },
  { "L-Stick Up",    SDL_GAMEPAD_AXIS_LEFTY,  true  },
  { "L-Stick Down",  SDL_GAMEPAD_AXIS_LEFTY,  false },
  { "R-Stick Left",  SDL_GAMEPAD_AXIS_RIGHTX, true  },
  { "R-Stick Right", SDL_GAMEPAD_AXIS_RIGHTX, false },
  { "R-Stick Up",    SDL_GAMEPAD_AXIS_RIGHTY, true  },
  { "R-Stick Down",  SDL_GAMEPAD_AXIS_RIGHTY, false },
  { "L Trigger",     SDL_GAMEPAD_AXIS_LEFT_TRIGGER,  false },
  { "R Trigger",     SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, false },
};

static bool AxisIsTrigger(int axis) {
  return axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ||
         axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
}

static const char *PadAxisDirectionName(int axis, bool negative) {
  for (int i = 0; i < (int)(sizeof(kPadAxisDirections) /
                            sizeof(kPadAxisDirections[0])); i++) {
    if (kPadAxisDirections[i].axis != axis) continue;
    if (AxisIsTrigger(axis) || kPadAxisDirections[i].negative == negative)
      return kPadAxisDirections[i].name;
  }
  return NULL;
}


const char *InputMap_BindingName(uint32 binding) {
  int code = INPUT_BIND_CODE(binding);
  switch (INPUT_BIND_KIND(binding)) {
    case kInputBind_Key:
      return code < SDL_SCANCODE_COUNT
          ? SDL_GetScancodeName((SDL_Scancode)code) : NULL;
    case kInputBind_PadButton:
      return code < SDL_GAMEPAD_BUTTON_COUNT ? kPadButtonNames[code] : NULL;
    case kInputBind_PadAxis:
      return PadAxisDirectionName(code, INPUT_BIND_NEG(binding));
    default: return NULL;
  }
}

/* Persisted (settings.ini) form. For keys the NUMBER is authoritative and the
 * name is only a human hint: SDL documents scancode names as "by design not
 * stable across platforms" and "unsuitable for creating a stable
 * cross-platform two-way mapping" — SDL_SCANCODE_LGUI prints "Left GUI" on
 * Linux but "Left Windows" on Windows, and RETURN/RETURN2 are BOTH "Return".
 * A settings.ini carried between platforms (Steam Cloud, copied prefs) used to
 * fail SDL_GetScancodeFromName and silently reset the binding to its default;
 * our own Start default is SDL_SCANCODE_RETURN, i.e. the ambiguous one.
 * Written as "Key 40 Return": a leading DECIMAL scancode, then the name as a
 * readability tail the reader ignores. (Not "#40" — StripInlineComment treats
 * a space-preceded '#' or ';' as the start of an ini comment, which would
 * truncate the value to "Key".) The legacy name-only form still parses.
 * InputMap_DescribeBinding is the pretty, name-only form for the MENU. */
int InputMap_FormatBinding(char *buffer, int buffer_size, uint32 binding) {
  int kind = INPUT_BIND_KIND(binding);
  int code = INPUT_BIND_CODE(binding);
  switch (kind) {
    case kInputBind_Key: {
      const char *name = SDL_GetScancodeName((SDL_Scancode)code);
      if (name && name[0])
        return snprintf(buffer, buffer_size, "Key %d %s", code, name);
      return snprintf(buffer, buffer_size, "Key %d", code);
    }
    case kInputBind_PadButton: {
      const char *name = code >= 0 && code < SDL_GAMEPAD_BUTTON_COUNT
          ? kPadButtonNames[code] : NULL;
      if (name)
        return snprintf(buffer, buffer_size, "Pad %s", name);
      return snprintf(buffer, buffer_size, "Pad Button %d", code);
    }
    case kInputBind_PadAxis: {
      const char *name = PadAxisDirectionName(code, INPUT_BIND_NEG(binding));
      if (name) return snprintf(buffer, buffer_size, "Pad %s", name);
      return snprintf(buffer, buffer_size, "Pad Axis %d %s", code,
                      INPUT_BIND_NEG(binding) ? "-" : "+");
    }
    default:
      break;
  }
  return snprintf(buffer, buffer_size, "Unbound");
}

/* Menu-facing form: identical to the persisted one EXCEPT that a key reads as
 * its plain name ("Return"), not the "#40 (Return)" storage spelling. Only
 * the settings-overlay display uses this; settings.ini always gets the
 * numeric form from InputMap_FormatBinding. */
int InputMap_DescribeBinding(char *buffer, int buffer_size, uint32 binding) {
  if (INPUT_BIND_KIND(binding) == kInputBind_Key) {
    int code = INPUT_BIND_CODE(binding);
    const char *name = SDL_GetScancodeName((SDL_Scancode)code);
    if (name && name[0]) return snprintf(buffer, buffer_size, "Key %s", name);
    return snprintf(buffer, buffer_size, "Key #%d", code);
  }
  return InputMap_FormatBinding(buffer, buffer_size, binding);
}

int InputMap_FormatBindingHint(char *buffer, int buffer_size, uint32 binding,
                              SDL_GamepadType gamepad_type) {
  if (!buffer || buffer_size <= 0) return 0;
  buffer[0] = 0;
  if (!binding) return 0;
  const int kind = INPUT_BIND_KIND(binding), code = INPUT_BIND_CODE(binding);
  if (kind == kInputBind_PadButton && code < SDL_GAMEPAD_BUTTON_COUNT) {
    static const char *const faces[] = {
      "", "A", "B", "X", "Y", "Cross", "Circle", "Square", "Triangle"};
    SDL_GamepadButtonLabel label = SDL_GetGamepadButtonLabelForType(
        gamepad_type, (SDL_GamepadButton)code);
    if (label > SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN &&
        label <= SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE)
      return snprintf(buffer, buffer_size, "%s", faces[label]);
    /* Unknown devices still use SDL's standard physical face positions. */
    if (code <= SDL_GAMEPAD_BUTTON_NORTH) {
      static const char *const standard[] = {"A", "B", "X", "Y"};
      return snprintf(buffer, buffer_size, "%s", standard[code]);
    }
    if (code == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER || code == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) {
      const bool left = code == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER;
      const bool playstation = gamepad_type == SDL_GAMEPAD_TYPE_PS3 ||
          gamepad_type == SDL_GAMEPAD_TYPE_PS4 || gamepad_type == SDL_GAMEPAD_TYPE_PS5;
      const bool nintendo = gamepad_type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO ||
          gamepad_type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT ||
          gamepad_type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT ||
          gamepad_type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR;
      return snprintf(buffer, buffer_size, "%s", playstation ? (left ? "L1" : "R1") :
          nintendo ? (left ? "L" : "R") : (left ? "LB" : "RB"));
    }
  }
  if (kind == kInputBind_PadAxis) {
    static const char *const axes[][2] = {
      {"LS Right", "LS Left"}, {"LS Down", "LS Up"},
      {"RS Right", "RS Left"}, {"RS Down", "RS Up"},
      {"LT", "LT"}, {"RT", "RT"}};
    if (code < SDL_GAMEPAD_AXIS_COUNT)
      return snprintf(buffer, buffer_size, "%s", axes[code][INPUT_BIND_NEG(binding)]);
  }
  const char *name = InputMap_BindingName(binding);
  if (name && name[0]) return snprintf(buffer, buffer_size, "%s", name);
  return InputMap_DescribeBinding(buffer, buffer_size, binding);
}

int InputMap_ActionHintForDevice(char *buffer, int buffer_size, InputAction action,
                                 InputClass device) {
  if (!buffer || buffer_size <= 0) return 0;
  buffer[0] = 0;
  if (action < 0 || action >= kInputAction_Count ||
      (device != kInputClass_Keyboard && device != kInputClass_Gamepad)) return 0;
  GamepadSlot *pad = SelectedGamepad();
  return InputMap_FormatBindingHint(buffer, buffer_size,
      g_settings.input_bind[device][action],
      pad ? SDL_GetGamepadType(pad->pad) : SDL_GAMEPAD_TYPE_STANDARD);
}

int InputMap_GameActionHint(char *buffer, int buffer_size, InputAction action) {
  const InputDeviceMode mode = InputMap_DeviceMode();
  if (!s_pad_count || mode == kInputDevice_Keyboard)
    s_hint_class = kInputClass_Keyboard;
  else if (InputMap_GameInputClass() == kInputClass_Gamepad)
    s_hint_class = kInputClass_Gamepad;
  else if (s_key_bits || s_host_key_held)
    s_hint_class = kInputClass_Keyboard;
  return InputMap_ActionHintForDevice(buffer, buffer_size, action, s_hint_class);
}

#include "app/input_button_prompts.inc"

static bool EqualsIgnoreCase(const char *a, const char *b) {
  for (; *a && *b; a++, b++) {
    char ca = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a;
    char cb = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
    if (ca != cb) return false;
  }
  return !*a && !*b;
}

bool InputMap_ParseBinding(const char *text, uint32 *binding) {
  if (!text || !binding) return false;
  while (*text == ' ') text++;
  if (!*text || EqualsIgnoreCase(text, "Unbound") ||
      EqualsIgnoreCase(text, "None")) {
    *binding = 0;
    return true;
  }
  if (!strncmp(text, "Key ", 4)) {
    const char *rest_key = text + 4;
    while (*rest_key == ' ') rest_key++;
    /* Name FIRST, number second. The whole remainder is offered to SDL as a
     * scancode name, which handles both the legacy name-only form ("Key Z")
     * and the names that are themselves digits ("Key 1" is SDL_SCANCODE_1,
     * NOT scancode number 1). Only when the remainder is not a valid name —
     * which is the case for our canonical "29 Z" (number + tail) and for a
     * bare "29" — does the leading decimal scancode win. That makes the
     * number authoritative exactly where it needs to be (cross-platform
     * configs, where the NAME may not resolve) without breaking the digit
     * names. */
    SDL_Scancode named = SDL_GetScancodeFromName(rest_key);
    if (named != SDL_SCANCODE_UNKNOWN) {
      *binding = INPUT_BIND_MAKE(kInputBind_Key, named, false);
      return true;
    }
    char *end = NULL;
    long value = strtol(rest_key, &end, 10);
    if (end == rest_key) return false;
    if (value <= 0 || value >= SDL_SCANCODE_COUNT) return false;
    if (*end != '\0' && *end != ' ') return false;
    *binding = INPUT_BIND_MAKE(kInputBind_Key, (int)value, false);
    return true;
  }
  if (strncmp(text, "Pad ", 4)) return false;
  const char *rest = text + 4;

  /* Trailing sign, if any, belongs to the axis form. */
  size_t length = strlen(rest);
  bool negative = false;
  char stem[64];
  if (length >= 2 && (rest[length - 1] == '+' || rest[length - 1] == '-') &&
      rest[length - 2] == ' ') {
    negative = rest[length - 1] == '-';
    length -= 2;
  }
  if (length >= sizeof(stem)) return false;
  memcpy(stem, rest, length);
  stem[length] = 0;

  for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT; i++) {
    if (kPadButtonNames[i] && EqualsIgnoreCase(stem, kPadButtonNames[i])) {
      *binding = INPUT_BIND_MAKE(kInputBind_PadButton, i, false);
      return true;
    }
  }
  for (int i = 0; i < (int)(sizeof(kPadAxisDirections) /
                           sizeof(kPadAxisDirections[0])); i++) {
    if (!EqualsIgnoreCase(stem, kPadAxisDirections[i].name)) continue;
    *binding = INPUT_BIND_MAKE(kInputBind_PadAxis, kPadAxisDirections[i].axis,
                               kPadAxisDirections[i].negative);
    return true;
  }
  /* Numeric fallbacks keep a hand-edited ini from being silently dropped. */
  int code = 0;
  if (sscanf(stem, "Button %d", &code) == 1) {
    *binding = INPUT_BIND_MAKE(kInputBind_PadButton, code, false);
    return true;
  }
  if (sscanf(stem, "Axis %d", &code) == 1) {
    *binding = INPUT_BIND_MAKE(kInputBind_PadAxis, code, negative);
    return true;
  }
  /* SDL's own wire names, for anyone hand-editing from an SDL mapping. */
  SDL_GamepadButton button = SDL_GetGamepadButtonFromString(stem);
  if (button != SDL_GAMEPAD_BUTTON_INVALID) {
    *binding = INPUT_BIND_MAKE(kInputBind_PadButton, button, false);
    return true;
  }
  SDL_GamepadAxis axis = SDL_GetGamepadAxisFromString(stem);
  if (axis != SDL_GAMEPAD_AXIS_INVALID) {
    *binding = INPUT_BIND_MAKE(kInputBind_PadAxis, axis, negative);
    return true;
  }
  return false;
}

/* --- Descriptor plumbing -------------------------------------------------- */

bool InputMap_DescribeRow(const SettingDesc *desc, InputAction *action,
                          InputClass *klass) {
  if (!desc || desc->type != kSettingType_Binding || !desc->field)
    return false;
  const uint32 *field = (const uint32 *)desc->field;
  const uint32 *base = &g_settings.input_bind[0][0];
  ptrdiff_t index = field - base;
  if (index < 0 || index >= kSettingsInputClasses * kSettingsInputActions)
    return false;
  if (klass) *klass = (InputClass)(index / kSettingsInputActions);
  if (action) *action = (InputAction)(index % kSettingsInputActions);
  return true;
}

/* Shared by every binding descriptor: "" restores that row's default, which
 * is why the row identity is recovered from the field pointer. */
bool InputMap_ParseBindingField(const char *text, void *field) {
  uint32 *slot = (uint32 *)field;
  ptrdiff_t index = slot - &g_settings.input_bind[0][0];
  if (index < 0 || index >= kSettingsInputClasses * kSettingsInputActions)
    return false;
  if (!text || !text[0]) {
    *slot = InputMap_DefaultBinding(
        (InputAction)(index % kSettingsInputActions),
        (InputClass)(index / kSettingsInputActions));
    return true;
  }
  uint32 parsed = 0;
  if (!InputMap_ParseBinding(text, &parsed)) return false;
  *slot = parsed;
  return true;
}

int InputMap_FormatBindingField(char *buffer, int buffer_size,
                                const void *field) {
  return InputMap_FormatBinding(buffer, buffer_size, *(const uint32 *)field);
}

SettingChangeResult InputMap_ApplyBinding(const SettingDesc *desc,
                                          uint32 binding) {
  InputAction action;
  InputClass klass;
  if (!InputMap_DescribeRow(desc, &action, &klass))
    return kSettingChange_Rejected;

  /* One physical control drives one action. Steal it from whichever row in
   * the same class already had it rather than leaving a silent double-bind
   * the player has to hunt for. */
  if (binding) {
    for (int i = 0; i < kSettingsInputActions; i++) {
      if (i == (int)action) continue;
      /* X is unused by the retail town menu. Its action-stage binding and
       * the scoped Describe binding may share a control independently. */
      if ((action == kInputAction_SimDescribe && i == kInputAction_X) ||
          (action == kInputAction_X && i == kInputAction_SimDescribe)) continue;
      /* Shooting only exists in live town flight, where the shared SNES
       * button is masked. Action stages and menus keep that button. */
      if ((INPUT_ACTION_IS_SHOOT(action) &&
           (i < kInputAction_PadCount || i == kInputAction_SimDescribe)) ||
          (INPUT_ACTION_IS_SHOOT(i) &&
           ((int)action < kInputAction_PadCount ||
            action == kInputAction_SimDescribe))) continue;
      if (g_settings.input_bind[klass][i] != binding) continue;
      for (int d = 0; d < g_setting_desc_count; d++) {
        const SettingDesc *other = &g_setting_descs[d];
        if (other->field == &g_settings.input_bind[klass][i])
          Settings_SetText(other, "Unbound");
      }
    }
  }

  char text[64];
  InputMap_FormatBinding(text, sizeof(text), binding);
  InputMap_Clear();
  return Settings_SetText(desc, text);
}

/* --- Runtime state -------------------------------------------------------- */

void InputMap_Clear(void) {
  StopRumble();
  s_key_bits = s_pad_bits = s_stick_bits = 0;
  s_host_axis_held = 0;
  s_host_key_held = 0;
  s_shot_held = s_shot_direction = 0;
  memset(s_key_down, 0, sizeof(s_key_down));
  memset(s_pad_button_down, 0, sizeof(s_pad_button_down));
  memset(s_pad_axis_value, 0, sizeof(s_pad_axis_value));
}

uint32 InputMap_State(void) {
  const InputDeviceMode mode = InputMap_DeviceMode();
  const uint32 pad = s_pad_bits & ~TwinStickMask(kInputClass_Gamepad);
  /* An explicit direction binding takes priority over the left stick. In
   * particular, switching to D-pad movement must not combine opposing inputs. */
  const uint32 stick = AnalogAngelActive() && (pad & kDirectionButtons) ?
      s_stick_bits & ~kDirectionButtons : s_stick_bits;
  return InputMap_ArbitrateState(mode, s_pad_count > 0,
                                 mode == kInputDevice_Auto && InputMap_GamepadIsActive(),
                                 s_key_bits & ~TwinStickMask(kInputClass_Keyboard),
                                 pad | stick);
}

static void SetActionBit(uint32 *bits, InputAction action, bool pressed) {
  if (action >= kInputAction_PadCount) return;
  if (pressed) *bits |= 1u << action;
  else *bits &= ~(1u << action);
}

void InputMap_HandleKey(int scancode, bool pressed, bool repeated) {
  if (scancode < 0 || scancode >= SDL_SCANCODE_COUNT) return;
  /* A repeat after Clear (menu/focus handoff) cannot start a new hold. */
  if (pressed && repeated && !s_key_down[scancode]) return;
  /* Deck Auto rejects keyboard button events regardless of pad activity. */
  if (pressed && g_settings.input_device == kInputDevice_Auto &&
      InputMap_DeviceMode() == kInputDevice_Gamepad && s_pad_count)
    return;
  s_key_down[scancode] = pressed;
  uint32 want = INPUT_BIND_MAKE(kInputBind_Key, scancode, false);
  for (int a = 0; a < kInputAction_Count; a++) {
    if (g_settings.input_bind[kInputClass_Keyboard][a] != want) continue;
    if (a < kInputAction_PadCount) {
      if (pressed && !repeated) s_last_pad_input = 0;
      if (!repeated) SetActionBit(&s_key_bits, (InputAction)a, pressed);
    } else if (INPUT_ACTION_IS_ANALOG(a)) {
      /* Polled, not dispatched — see InputMap_AnalogAction. */
    } else {
      /* Edge host action on the keyboard. Only rows that settings.c actually
       * publishes a keyboard binding for can land here: the menu/pause/state
       * actions store kInputBind_None (0), which never equals a real
       * scancode's binding word, so their hard-wired hotkeys stay the only
       * keyboard path to them (input_map.h). Retain both defenses against
       * repeat: SDL's explicit repeat flag remains authoritative even if a
       * platform emits an unusual intervening key state, while per-action
       * held memory rejects duplicate non-repeat down events. */
      bool was_held = (s_host_key_held & (1u << a)) != 0;
      if (pressed) s_host_key_held |= 1u << a;
      else s_host_key_held &= ~(1u << a);
      if (pressed && !repeated && !was_held && s_action_handler)
        s_action_handler((InputAction)a);
    }
  }
}

/* Axis magnitude at which a stick/trigger counts as "pressed" for a binding.
 * Deliberately higher than the stick-as-D-pad threshold: a bound trigger
 * should not fire on a resting finger. */
enum { kAxisPressThreshold = 20000, kAxisReleaseThreshold = 12000,
       kAnalogTriggerDeadzonePercent = 12 };

bool InputMap_AxisBindingHeld(uint32 binding, int value, bool was_held) {
  bool negative = INPUT_BIND_NEG(binding);
  int magnitude = negative ? -value : value;
  return magnitude > (was_held ? kAxisReleaseThreshold : kAxisPressThreshold);
}

static int LeftStickDeadzonePercent(void) {
  int percent = g_settings.input_stick_deadzone;
  if (percent < kInputStickDeadzoneMinimumPercent)
    percent = kInputStickDeadzoneMinimumPercent;
  if (percent > kInputStickDeadzoneMaximumPercent)
    percent = kInputStickDeadzoneMaximumPercent;
  return percent;
}

static int StickDeadzone(void) {
  return kInputAxisMaximumMagnitude * LeftStickDeadzonePercent() / kPercentScale;
}

static int RightStickDeadzonePercent(void) {
  int percent = g_settings.input_cam_deadzone;
  if (percent < kInputCameraDeadzoneMinimumPercent)
    percent = kInputCameraDeadzoneMinimumPercent;
  if (percent > kInputCameraDeadzoneMaximumPercent)
    percent = kInputCameraDeadzoneMaximumPercent;
  return percent;
}

static InputStickSample SampleStick(const GamepadSlot *pad, SDL_GamepadAxis x_axis,
                                   int deadzone_percent, bool available, bool radial) {
  InputStickSample sample = {.deadzone_percent = deadzone_percent, .available = available,
                             .radial = radial};
  if (!available) return sample;
  sample.x = pad->stick_axes[x_axis];
  sample.y = pad->stick_axes[x_axis + 1];
  const int limit = kInputAxisMaximumMagnitude * deadzone_percent / kPercentScale;
  sample.outside_deadzone = abs(sample.x) > limit || abs(sample.y) > limit ||
      (radial && ActRaiserAngel_EncodeStick(sample.x, sample.y, deadzone_percent) !=
          AR_ANGEL_STICK_ENABLED);
  return sample;
}

void InputMap_GetStickSamples(InputStickSample *left, InputStickSample *right) {
  const GamepadSlot *pad = SelectedGamepad();
  *left = SampleStick(pad, SDL_GAMEPAD_AXIS_LEFTX, LeftStickDeadzonePercent(),
                      pad && pad->has_left_stick, g_settings.input_analog_angel);
  *right = SampleStick(pad, SDL_GAMEPAD_AXIS_RIGHTX, RightStickDeadzonePercent(),
                       pad && pad->has_right_stick, false);
}

static bool AxisIsActive(int axis, int value, int left_deadzone, int right_deadzone) {
  if (axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)
    return value > kAxisPressThreshold;
  const int deadzone = axis <= SDL_GAMEPAD_AXIS_LEFTY ? left_deadzone : right_deadzone;
  return value < -deadzone || value > deadzone;
}

static bool PhysicalGamepadIsActive(GamepadSlot *selected, int left_deadzone, int right_deadzone) {
  for (int button = 0; button < SDL_GAMEPAD_BUTTON_COUNT; button++)
    if (SDL_GetGamepadButton(selected->pad, (SDL_GamepadButton)button))
      return true;
  for (int axis = 0; axis < SDL_GAMEPAD_AXIS_COUNT; axis++) {
    const int value = SDL_GetGamepadAxis(selected->pad, (SDL_GamepadAxis)axis);
    if (AxisIsActive(axis, value, left_deadzone, right_deadzone))
      return true;
  }
  return false;
}

bool InputMap_GamepadIsActive(void) {
  if (!s_pad_count) return false;
  if (s_pad_bits || s_stick_bits || s_host_axis_held) return true;

  for (int button = 0; button < SDL_GAMEPAD_BUTTON_COUNT; button++)
    if (s_pad_button_down[button]) return true;
  if (AnalogAngelActive() &&
      ActRaiserAngel_EncodeStick(s_pad_axis_value[SDL_GAMEPAD_AXIS_LEFTX],
                                s_pad_axis_value[SDL_GAMEPAD_AXIS_LEFTY],
                                LeftStickDeadzonePercent()) != AR_ANGEL_STICK_ENABLED)
    return true;
  const int left_percent = LeftStickDeadzonePercent(), right_percent = RightStickDeadzonePercent();
  const int left_deadzone = kInputAxisMaximumMagnitude * left_percent / kPercentScale;
  const int right_deadzone = kInputAxisMaximumMagnitude * right_percent / kPercentScale;
  for (int axis = 0; axis < SDL_GAMEPAD_AXIS_COUNT; axis++) {
    if (AxisIsActive(axis, s_pad_axis_value[axis], left_deadzone, right_deadzone))
      return true;
  }

  /* SDL pumps the physical state before delivering the queued events. Reading
   * the open device here catches a pad event whose synthesized keyboard twin
   * happens to appear earlier in that queue. */
  GamepadSlot *selected = SelectedGamepad();
  if (!selected || !selected->pad) return false;
  if (HostGamepadPoll_Enabled())
    return HostGamepadPoll_PhysicalActive(selected->id, (unsigned)left_percent,
                                          (unsigned)right_percent, kAxisPressThreshold);
  if (!s_watching_gamepads) return PhysicalGamepadIsActive(selected, left_deadzone, right_deadzone);
  /* The watch invalidates at enqueue time. A synthesized keyboard event can
   * still see physical activity before the corresponding pad event is read. */
  const int event = SDL_GetAtomicInt(&s_gamepad_event);
  if (s_physical_activity.id != selected->id ||
      s_physical_activity.event != event ||
      s_physical_activity.left_deadzone != left_deadzone ||
      s_physical_activity.right_deadzone != right_deadzone) {
    s_physical_activity.id = selected->id;
    s_physical_activity.event = event;
    s_physical_activity.left_deadzone = left_deadzone;
    s_physical_activity.right_deadzone = right_deadzone;
    s_physical_activity.active = PhysicalGamepadIsActive(selected, left_deadzone, right_deadzone);
  }
  return s_physical_activity.active;
}

bool InputMap_ShouldAcceptKeyboard(InputDeviceMode mode,
                                   bool gamepad_connected,
                                   bool gamepad_active) {
  if (mode == kInputDevice_Keyboard) return true;
  if (!gamepad_connected) return true;  /* gamepad-mode safety valve */
  if (mode == kInputDevice_Gamepad) return false;
  return !gamepad_active;
}

InputClass InputMap_GameInputClass(void) {
  const InputDeviceMode mode = InputMap_DeviceMode();
  const bool keyboard = InputMap_ShouldAcceptKeyboard(
      mode, s_pad_count > 0, mode == kInputDevice_Auto && InputMap_GamepadIsActive());
  return keyboard ? kInputClass_Keyboard : kInputClass_Gamepad;
}

uint32 InputMap_AnalogAngel(void) {
  if (!AnalogAngelActive() || !s_pad_count ||
      InputMap_GameInputClass() != kInputClass_Gamepad ||
      (s_pad_bits & ~TwinStickMask(kInputClass_Gamepad) & kDirectionButtons))
    return 0;
  return ActRaiserAngel_EncodeStick(s_pad_axis_value[SDL_GAMEPAD_AXIS_LEFTX],
                                   s_pad_axis_value[SDL_GAMEPAD_AXIS_LEFTY],
                                   LeftStickDeadzonePercent());
}

uint32 InputMap_ArbitrateState(InputDeviceMode mode, bool gamepad_connected, bool gamepad_active,
                               uint32 keyboard_state, uint32 gamepad_state) {
  const bool keyboard = InputMap_ShouldAcceptKeyboard(mode, gamepad_connected, gamepad_active);
  const uint32 state = keyboard ? keyboard_state : gamepad_state;
  return state & 0xFFFu;
}

void InputMap_HandlePadButton(SDL_GamepadButton button, bool pressed) {
  if (button < 0 || button >= SDL_GAMEPAD_BUTTON_COUNT) return;
  if (pressed && SelectedGamepad()) s_last_pad_input = SelectedGamepad()->id;
  const bool was_pressed = s_pad_button_down[button];
  s_pad_button_down[button] = pressed;
  uint32 want = INPUT_BIND_MAKE(kInputBind_PadButton, button, false);
  for (int a = 0; a < kInputAction_Count; a++) {
    if (g_settings.input_bind[kInputClass_Gamepad][a] != want) continue;
    if (a < kInputAction_PadCount) {
      SetActionBit(&s_pad_bits, (InputAction)a, pressed);
    } else if (INPUT_ACTION_IS_ANALOG(a)) {
      /* Polled, not dispatched — see InputMap_AnalogAction. */
    } else if (pressed && !was_pressed && s_action_handler) {
      s_action_handler((InputAction)a);
    }
  }
}

/* Host actions bound to an axis are edge-triggered; s_host_axis_held remembers
 * the last evaluated state per action so holding a trigger does not repeat. */

static void HandlePadAxis(SDL_GamepadAxis axis, int value) {
  if (axis >= 0 && axis < SDL_GAMEPAD_AXIS_COUNT)
    s_pad_axis_value[axis] = value;
  for (int a = 0; a < kInputAction_Count; a++) {
    uint32 binding = g_settings.input_bind[kInputClass_Gamepad][a];
    if (INPUT_BIND_KIND(binding) != kInputBind_PadAxis) continue;
    if (INPUT_BIND_CODE(binding) != (int)axis) continue;
    if (a < kInputAction_PadCount) {
      bool was_held = (s_pad_bits & (1u << a)) != 0;
      SetActionBit(&s_pad_bits, (InputAction)a,
                   InputMap_AxisBindingHeld(binding, value, was_held));
    } else if (INPUT_ACTION_IS_ANALOG(a)) {
      /* Polled, not dispatched. */
    } else if (s_action_handler) {
      bool was_held = (s_host_axis_held & (1u << a)) != 0;
      bool held = InputMap_AxisBindingHeld(binding, value, was_held);
      if (held) s_host_axis_held |= 1u << a;
      else s_host_axis_held &= ~(1u << a);
      if (held && !was_held) s_action_handler((InputAction)a);
    }
  }

  if (!g_settings.input_stick_as_dpad) return;
  int deadzone = StickDeadzone();
  if (axis == SDL_GAMEPAD_AXIS_LEFTX) {
    SetActionBit(&s_stick_bits, kInputAction_Left, value < -deadzone);
    SetActionBit(&s_stick_bits, kInputAction_Right, value > deadzone);
  } else if (axis == SDL_GAMEPAD_AXIS_LEFTY) {
    SetActionBit(&s_stick_bits, kInputAction_Up, value < -deadzone);
    SetActionBit(&s_stick_bits, kInputAction_Down, value > deadzone);
  }
}

/* 0..1 deflection of one binding right now. Sticks scale past the camera
 * deadzone so a light touch nudges rather than slews; triggers use their full
 * 0..kInputAxisMaximumMagnitude travel from a small dead spot. */
static float BindingMagnitude(uint32 binding) {
  int kind = INPUT_BIND_KIND(binding);
  int code = INPUT_BIND_CODE(binding);
  switch (kind) {
    case kInputBind_Key:
      return code >= 0 && code < SDL_SCANCODE_COUNT && s_key_down[code]
          ? 1.0f : 0.0f;
    case kInputBind_PadButton:
      return code >= 0 && code < SDL_GAMEPAD_BUTTON_COUNT &&
             s_pad_button_down[code] ? 1.0f : 0.0f;
    case kInputBind_PadAxis: {
      if (code < 0 || code >= SDL_GAMEPAD_AXIS_COUNT) return 0.0f;
      int value = s_pad_axis_value[code];
      /* A trigger rests at 0 and only travels positive; its binding's sign is
       * meaningless, so accept it whichever way the row was captured. */
      bool trigger = code == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ||
                     code == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
      int magnitude = trigger ? value
                              : (INPUT_BIND_NEG(binding) ? -value : value);
      if (magnitude <= 0) return 0.0f;
      const int percent = trigger ? kAnalogTriggerDeadzonePercent :
          code <= SDL_GAMEPAD_AXIS_LEFTY ? LeftStickDeadzonePercent() : RightStickDeadzonePercent();
      int deadzone =
          kInputAxisMaximumMagnitude * percent / kPercentScale;
      if (magnitude <= deadzone) return 0.0f;
      float scaled = (float)(magnitude - deadzone) /
          (float)(kInputAxisMaximumMagnitude - deadzone);
      return scaled > 1.0f ? 1.0f : scaled;
    }
    default:
      return 0.0f;
  }
}

float InputMap_AnalogAction(InputAction action) {
  if (action < 0 || action >= kInputAction_Count) return 0.0f;
  return BindingMagnitude(g_settings.input_bind[InputMap_GameInputClass()][action]);
}

static bool BindingIsHeld(uint32 binding, bool was_held) {
  const int kind = INPUT_BIND_KIND(binding);
  const int code = INPUT_BIND_CODE(binding);
  if (kind == kInputBind_Key)
    return code >= 0 && code < SDL_SCANCODE_COUNT && s_key_down[code];
  if (kind == kInputBind_PadButton)
    return code >= 0 && code < SDL_GAMEPAD_BUTTON_COUNT &&
           s_pad_button_down[code];
  if (kind == kInputBind_PadAxis &&
      code >= 0 && code < SDL_GAMEPAD_AXIS_COUNT)
    return InputMap_AxisBindingHeld(
        binding, s_pad_axis_value[code], was_held);
  return false;
}

bool InputMap_ActionHeld(InputAction action) {
  if (action < 0 || action >= kInputAction_Count) return false;
  const bool keyboard = BindingIsHeld(
      g_settings.input_bind[kInputClass_Keyboard][action], false);
  const bool gamepad = BindingIsHeld(
      g_settings.input_bind[kInputClass_Gamepad][action],
      (s_host_axis_held & (1u << action)) != 0);
  /* Edge-triggered host bindings dispatch from either configured device in
   * every input mode. Preserve whichever physical source produced that edge:
   * the ordinary game-input arbiter must not cancel a keyboard hold merely
   * because a connected pad is active (or vice versa). */
  return keyboard || gamepad;
}

uint8_t InputMap_TwinStickShot(void) {
  if (!s_twin_stick_active) {
    s_shot_held = s_shot_direction = 0;
    return 0;
  }
  const InputClass device = InputMap_GameInputClass();
  uint8_t held = 0;
  for (unsigned d = 0; d < 4; ++d)
    if (BindingIsHeld(g_settings.input_bind[device][kInputAction_ShootUp + d],
                      (s_shot_held & (1u << d)) != 0))
      held |= (uint8_t)(1u << d);
  const uint8_t pressed = held & ~s_shot_held;
  s_shot_held = held;
  for (unsigned d = 0; d < 4; ++d)
    if (pressed & (1u << d)) { s_shot_direction = (uint8_t)(d + 1); break; }
  if (s_shot_direction && !(held & (1u << (s_shot_direction - 1)))) {
    s_shot_direction = 0;
    for (unsigned d = 0; d < 4 && !s_shot_direction; ++d)
      if (held & (1u << d)) s_shot_direction = (uint8_t)(d + 1);
  }
  return s_shot_direction;
}

bool InputMap_GameActionHeld(InputAction action) {
  if (action < 0 || action >= kInputAction_Count) return false;
  const InputClass device = InputMap_GameInputClass();
  return BindingIsHeld(g_settings.input_bind[device][action],
                       device == kInputClass_Gamepad && (s_host_axis_held & (1u << action)) != 0);
}

void InputMap_HandleEvent(const SDL_Event *event) {
  if (!event) return;
  switch (event->type) {
    case SDL_EVENT_GAMEPAD_ADDED:
      AddGamepad(event->gdevice.which);
      break;
    case SDL_EVENT_GAMEPAD_REMOVED:
      RemoveGamepad(event->gdevice.which);
      break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
      if (!JoystickIsSelected(event->gbutton.which)) break;
      InputMap_HandlePadButton(
          (SDL_GamepadButton)event->gbutton.button,
          event->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
      break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
      InputMap_ObserveStickMotion(event);
      if (!JoystickIsSelected(event->gaxis.which)) break;
      if (AxisIsActive(event->gaxis.axis, event->gaxis.value,
          kInputAxisMaximumMagnitude * LeftStickDeadzonePercent() / kPercentScale,
          kInputAxisMaximumMagnitude * RightStickDeadzonePercent() / kPercentScale))
        s_last_pad_input = event->gaxis.which;
      HandlePadAxis((SDL_GamepadAxis)event->gaxis.axis, event->gaxis.value);
      break;
    default:
      break;
  }
}

bool InputMap_KeyRequiresHandoff(int scancode) {
  if (scancode < 0 || scancode >= SDL_SCANCODE_COUNT) return true;
  const uint32 binding = INPUT_BIND_MAKE(kInputBind_Key, scancode, false);
  for (int a = kInputAction_PadCount; a < kInputAction_EdgeEnd; ++a)
    if (g_settings.input_bind[kInputClass_Keyboard][a] == binding) return true;
  return false;
}

bool InputMap_TryHandleStreamEvent(const SDL_Event *event) {
  if (!event) return false;
  const bool axis = event->type == SDL_EVENT_GAMEPAD_AXIS_MOTION;
  const bool button = event->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ||
      event->type == SDL_EVENT_GAMEPAD_BUTTON_UP;
  if (!axis && !button) return false;
  const int code = axis ? event->gaxis.axis : event->gbutton.button;
  if (!JoystickIsSelected(axis ? event->gaxis.which : event->gbutton.which)) {
    if (axis) InputMap_ObserveStickMotion(event);
    return true;
  }
  for (int a = kInputAction_PadCount; a < kInputAction_EdgeEnd; ++a) {
    const uint32 binding = g_settings.input_bind[kInputClass_Gamepad][a];
    if (INPUT_BIND_KIND(binding) != (axis ? kInputBind_PadAxis : kInputBind_PadButton) ||
        INPUT_BIND_CODE(binding) != code) continue;
    if (!axis || code < 0 || code >= SDL_GAMEPAD_AXIS_COUNT) return false;
    /* Camera axes only update held host state. Bindings shared with an edge
     * action must still hand off, including release of a held edge. */
    int deadzone = kInputAxisMaximumMagnitude * RightStickDeadzonePercent() / kPercentScale;
    if (deadzone > kAxisReleaseThreshold) deadzone = kAxisReleaseThreshold;
    if (abs(event->gaxis.value) > deadzone || abs(s_pad_axis_value[code]) > deadzone)
      return false;
  }
  InputMap_HandleEvent(event);
  return true;
}

/* Menu-nav edge tracking is kept apart from gameplay bits so opening the
 * overlay (which clears those) cannot desynchronize it. */

bool InputMap_ActionForEvent(const SDL_Event *event, InputAction *action,
                             bool *pressed) {
  if (!event) return false;

  if (event->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ||
      event->type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
    if (!JoystickIsSelected(event->gbutton.which)) return false;
    uint32 want = INPUT_BIND_MAKE(kInputBind_PadButton, event->gbutton.button,
                                  false);
    for (int a = 0; a < kInputAction_Count; a++) {
      if (g_settings.input_bind[kInputClass_Gamepad][a] != want) continue;
      if (action) *action = (InputAction)a;
      if (pressed) *pressed = event->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
      return true;
    }
    return false;
  }

  if (event->type != SDL_EVENT_GAMEPAD_AXIS_MOTION) return false;
  if (!JoystickIsSelected(event->gaxis.which)) return false;
  int axis = event->gaxis.axis;
  int value = event->gaxis.value;

  for (int a = 0; a < kInputAction_Count; a++) {
    bool held;
    uint32 binding = g_settings.input_bind[kInputClass_Gamepad][a];
    bool was_held = (s_menu_axis_held & (1u << a)) != 0;
    if (INPUT_BIND_KIND(binding) == kInputBind_PadAxis &&
        INPUT_BIND_CODE(binding) == axis) {
      held = InputMap_AxisBindingHeld(binding, value, was_held);
    } else if (g_settings.input_stick_as_dpad &&
               ((axis == SDL_GAMEPAD_AXIS_LEFTX &&
                 (a == kInputAction_Left || a == kInputAction_Right)) ||
                (axis == SDL_GAMEPAD_AXIS_LEFTY &&
                 (a == kInputAction_Up || a == kInputAction_Down)))) {
      int deadzone = StickDeadzone();
      bool negative = a == kInputAction_Left || a == kInputAction_Up;
      held = negative ? value < -deadzone : value > deadzone;
    } else {
      continue;
    }
    if (held == was_held) continue;
    if (held) s_menu_axis_held |= 1u << a;
    else s_menu_axis_held &= ~(1u << a);
    if (action) *action = (InputAction)a;
    if (pressed) *pressed = held;
    return true;
  }
  return false;
}

bool InputMap_DecodeEvent(const SDL_Event *event, InputClass klass,
                          uint32 *binding) {
  if (!event || !binding) return false;
  if (klass == kInputClass_Keyboard) {
    if (event->type != SDL_EVENT_KEY_DOWN || event->key.repeat) return false;
    *binding = INPUT_BIND_MAKE(kInputBind_Key, event->key.scancode, false);
    return true;
  }
  /* Capture deliberately accepts ANY connected pad, unlike the gameplay path
   * which honours input_gamepad_slot: whichever control the player physically
   * pressed is the one they meant to bind, and refusing it would just leave
   * the row stuck waiting with no explanation. */
  if (event->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
    *binding = INPUT_BIND_MAKE(kInputBind_PadButton, event->gbutton.button,
                               false);
    return true;
  }
  if (event->type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
    int value = event->gaxis.value;
    if (value > kAxisPressThreshold) {
      *binding = INPUT_BIND_MAKE(kInputBind_PadAxis, event->gaxis.axis, false);
      return true;
    }
    if (value < -kAxisPressThreshold) {
      *binding = INPUT_BIND_MAKE(kInputBind_PadAxis, event->gaxis.axis, true);
      return true;
    }
  }
  return false;
}
