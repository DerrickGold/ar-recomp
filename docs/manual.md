# Player manual

Use this guide to change controls, adjust graphics and sound, manage saves,
and replace artwork or music. For installation, start with the
[Quick start](../README.md#quick-start). In the game, press **Esc**, **F1**, or
**L3** to open settings and read help for the selected option.

**Contents**

- [Launching the game](#launching-the-game)
- [Configuration files](#configuration-files)
- [Controls](#controls)
- [Host hotkeys](#host-hotkeys)
- [The settings overlay](#the-settings-overlay)
- [Graphics presets](#graphics-presets)
- [Display and scaling](#display-and-scaling)
- [Audio](#audio)
- [Save slots](#save-slots)
- [Save editor](#save-editor)
- [Scene inspector](#scene-inspector)
- [Cheats](#cheats)
- [Enhancements](#enhancements)
- [Level warp](#level-warp)
- [Asset replacement (HD art & music)](#asset-replacement-hd-art--music)
- [Manual page-turn geometry](#manual-page-turn-geometry)

## Launching the game

After building, select **Play ActRaiser** in the Builder. You can also open
the game directly: `ActRaiserRecomp.app` on macOS,
`ActRaiserRecomp.exe` on Windows, or `ActRaiserRecomp.AppImage` on Linux and
Steam Deck. On Android, select **Play ActRaiser** in the Builder app.

Older folder bundles use `run-game.command` on macOS, `run-game.bat` on
Windows, or `run-game.sh` on Linux. These scripts need no arguments.

<details>
<summary>Source builds and diagnostic logs</summary>

Launch a source build directly:

```sh
./build-release/ActRaiserRecomp ar.sfc --config config.ini        # normal play
./build-release/ActRaiserRecomp ar.sfc --config dev-config.ini    # cheats + debug flags on
```

(The `play` preset builds into `build-release/`; the `dev` preset builds into
`build/`.)

Every launch prints one authoritative `[runner-trace]` line. Normal play and
packaged builds report `recorder=excluded deep_instrumentation=excluded
mode=off`; they do not contain the JSONL/anomaly-watch recorder or generated
CPU trace probes. The `dev` preset reports `recorder=included` and
`deep_instrumentation=excluded`; the `trace` preset includes both. A present
recorder still defaults to `mode=off` until `SNESRECOMP_TRACE_FILE` or
`SNESRECOMP_TRACE_WATCH_FILE` is set. The same resolved fields are recorded in
the run's `run_info.txt`, so replay and benchmark artifacts identify their
diagnostic overhead without relying on a build-directory name.

Development and trace builds also create a timestamped `runs/` diagnostic
bundle by default. The game applies retention when it starts an automatic
bundle. It keeps up to eight
temporary bundles for seven days, with a combined 512 MiB budget for completed
bundles. Automatic runtime text logs stop at approximately 16 MiB per file.
Opt-in traces, screenshots, and dumps count toward retention once the run ends.
Set `AR_ENABLE_RUN_DIR=1` to enable temporary bundles in a packaged build, or
`AR_NO_RUN_DIR=1` to disable automatic bundling.

Use `--log-dir /path/to/new-capture` to preserve a one-off run. The destination
must be new or empty. It receives game and SDL diagnostics in `console.log`,
run metadata, dumps, and enabled diagnostics with bare output filenames.
Third-party stdout and stderr remain on their original streams. Explicit
output paths still go to the locations you specify. Preserved captures are
exempt from automatic retention and the text-log size limit. If a trace cannot
finish cleanly, its uniquely named `.partial` file stays available for
inspection. You can reuse the requested output path on the next run.

`--config <file>` **replaces** the default `config.ini` load entirely (the file
you pass carries its own `[Graphics]`/`[Sound]` sections too), so
`dev-config.ini` and `nocheats-config.ini` are complete, self-contained configs,
not overlays.

</details>

All paths below are relative to the selected **game data directory**. Portable
folder releases keep data beside the game; portable native apps use their
`.portable` file to select a data folder. Without that file, macOS and Linux
game apps use the locations below:

| Platform | Default game data directory |
| --- | --- |
| Windows | The game folder |
| macOS | `~/Library/Application Support/ActRaiserRecomp/game` |
| Linux | `$XDG_DATA_HOME/ActRaiserRecomp/game`, or `~/.local/share/ActRaiserRecomp/game` |

The macOS/Linux launcher's `--data-dir`, `--portable`, and `--global` options
control that choice. Source builds use their launch directory unless given
an explicit data directory. See [storage and moving an installation](desktop-packaging.md#portable-and-per-user-storage)
before copying saves between locations.

## Configuration files

### `config.ini`

`config.c` reads only the keys below. The `[KeyMap]` and `[GamepadMap]` sections
are placeholders; configure input from the settings overlay. These keys also
have no effect: `Autosave`, `DisableFrameDelay`, `SkipLauncher`,
`EnableSnes9xOracle`, and `WindowSize`. `LinearFiltering`, `NoSpriteLimits`, and
`AudioChannels` are parsed only for compatibility.

**Real config keys** (`[Graphics]`/`[Sound]`):

| Key | Effect |
|---|---|
| `WindowScale` | integer window scale factor |
| `Fullscreen` | desktop-fullscreen window mode; live changes are supported by the settings registry |
| `ExtendedAspectRatio` | live screen ratio: `4:3`/legacy `off`, `16:9`, or `16:10` |
| `AspectPAR` | live pixel shape: `4:3` for SNES pixel-aspect correction or `square` |
| `IgnoreAspectRatio` | disable logical-size aspect correction and stretch to the window |
| `EnableAudio`, `AudioFreq`, `AudioSamples` | audio output settings; enable/disable is live, frequency cycles through `32040`/`44100`/`48000` Hz, and format changes apply on restart |

These legacy names feed the same settings registry as the menu and
`settings.ini`; runtime code reads the resolved `g_settings` values.

### Persistent user settings (`settings.ini`)

`settings.ini` loads after the selected `config.ini`. It contains user-owned
keys such as `window_scale`, `extended_aspect`, `pixel_aspect`, `audio_enabled`,
`audio_master_volume`, `settings_menu_layout`, `menu_scale_percent`, and
`ws_sprites`. Saving settings rewrites this file atomically and leaves
`config.ini` untouched.

**Video → General → Settings menu layout** switches between **Classic** and
**Touch** immediately. Touch works with a mouse, keyboard, or controller as
well as a touchscreen. **Auto** picks Classic on desktop and Touch on Android.
This changes the settings menu's layout, independently of your graphics preset.

Resolution order is:

```text
built-in defaults < config.ini < settings.ini < real environment < live changes
```

Known `AR_*` settings in `config.ini` use the config tier. Diagnostic-only
`AR_*` and `SNESREF_*` keys retain the environment bridge, so command-line
environment values override both files.

## Language and regional choices

Open **Settings → Language** to choose the **Interface language** for the
menus and the **Text source** for game dialogue. Choose an installed pack by
name. Use the **Enhanced font** tab to adjust its appearance. The built-in
US text supports native or enhanced fonts; translations use enhanced rendering.
See [language packs](language-packs.md) for installation and authoring.

Open **Settings → Regions** for regional rules. **Presets** lets you choose,
review and apply a whole gameplay or artwork/music preset; browsing applies
nothing. Other tabs contain independent feature choices, not parent settings.
Difficulty adjustments work with any region's base combat rules. US remains
the default. Gold impact notes and mid-game confirmations
explain town consequences without requiring a new game.
Choices are saved immediately for the selected slot, including at the title
screen, and survive restarting. Empty slots retain a new-game setup; occupied
slots update their campaign settings without saving gameplay progress.
Changes wait for safe boundaries. Population support changes require a
confirmed redevelopment at the Palace with a recovery backup; continue the
game before requesting one. The Progress Log still saves gameplay progress.
Press SNES **X** or **F3** on a regional option to read its full description;
Up/Down scrolls, Left/Right pages, and Back/Esc returns to the same option.

The [regional settings reference](actraiser-1/regional-settings.md) explains each group,
pending changes and save recovery. Some artwork and music need a locally
extracted [regional media package](actraiser-1/regional-media.md); missing media falls back
to US assets without changing your requested region or language.

The experimental **Randomizer** section appears with **Show debug settings**
enabled. Configure its content and regional rolls at the title screen before
New Game; their seed and options belong to that campaign and are restored on
Continue. Independent Action and Town options can roll regional rules as well
as the existing content shuffles. **Randomizer → Bosses** has separate Death
Heim order controls, which can be changed before entering the rush.
See [Seeded campaigns](actraiser-1/randomizer.md) for exclusions and backup requirements.

## Death Heim boss rush

Open **System → Game → Quality of life** before entering Death Heim. **Death
Heim boss roster** chooses the fights before the final boss:

| Roster | Fights | Order with shuffle off |
| --- | ---: | --- |
| Standard | Six Act 2 bosses | Fillmore through Northwall |
| Act boss swap | Six Act 1 bosses | Fillmore through Northwall |
| Extended boss rush | All twelve bosses | Each city's Act 1, then Act 2, from Fillmore through Northwall |

To change the order, enable **Show debug settings** under **System → Tools**,
then open **Randomizer → Bosses**. **Shuffle boss order** changes only the order
of the selected roster, without repeats. It can place an Act 2 fight before
that city's Act 1 fight in Extended mode. The final boss always comes last,
with its original forms. **Boss order
seed** accepts `0`–`999999999`; the same roster, seed and algorithm produce the
same sequence. These controls work with the Randomizer master switch off and
use a dedicated seed, independent of enemy, item and regional rolls. Hiding
debug settings does not turn off a saved boss-order shuffle.

Act 1 bosses fight at their boss positions in their original levels. You
teleport into each arena with the fight ready to begin, and teleport back to
Death Heim's hub after each victory. Death Heim's music continues through
these fights. Each statue keeps its city identity:
in Extended mode, its screen-left eye represents Act 1 and its screen-right
eye represents Act 2. Defeating that boss extinguishes its eye. Aitos has one
visible eye: it flashes after the first victory and stays lit, then goes dark
after both bosses are defeated. Standard and Act boss swap extinguish all of
a statue's eyes when that city's fight is complete.
Losing a life retries the current encounter; completed fights and the order
remain unchanged. Leaving the rush starts a fresh sequence of fights on the
next entry, using the same saved recipe.

The three choices are locked during a rush, including Act 1 fights in ordinary
city maps, and during input recording or replay. In managed save slots, edits
are saved immediately with that campaign or its prepared new-game setup.
They do not save gameplay progress. Continue restores the campaign's choices;
older saves use Standard with shuffle off and seed `1`. Keep the checkpoint
companion when moving saves, or use a complete campaign export. This feature
does not add mid-rush saving or enable debug snapshot restore.

The corresponding preference keys are:

| `settings.ini` key | Values | Default | Environment alias |
| --- | --- | --- | --- |
| `death_heim_roster` | `standard`, `act1`, `extended` | `standard` | `AR_DEATH_HEIM_ROSTER` |
| `death_heim_shuffle_order` | `Off`, `On` | `Off` | `AR_DEATH_HEIM_SHUFFLE_ORDER` |
| `death_heim_seed` | `0`–`999999999` | `1` | `AR_DEATH_HEIM_SEED` |

These preferences seed new setups; a saved campaign's recipe takes precedence
on Continue. Standard with shuffle off retains the original rush execution.
The **Action → Scene → Death Heim** controls remain separate visual options.
For the native arena, teleport, music and save contracts, see the
[Death Heim technical reference](https://github.com/DerrickGold/ar-recomp/blob/main/docs/actraiser-1/death-heim-boss-rush.md).

## Controls

**Settings → Controls** stores separate keyboard and gamepad bindings. *Input
device* selects which set feeds the game; *Auto* keeps both active. *Configure
bindings for* selects the set being edited. To rebind a row, press Return (or
SNES B), then press the new key or button. `A` (SNES Y) restores the default;
Escape cancels. Changes are saved immediately to `settings.ini` as
`bind_key_*` or `bind_pad_*`.

Keyboard bindings are stored by **physical key position** (SDL scancode), so a
layout change moves with the keys rather than the letters. The defaults are:

| Key(s) | Function |
|---|---|
| Arrow keys | D-pad |
| `Z` | primary action button (SNES B) |
| `X`, `A`, `S` | SNES A, Y, X |
| `Q`, `W` | SNES L, R |
| Return, Right Shift | Start, Select |

### Unresponsive input after launch

If the picture still animates but even Esc/F1 does nothing, keep the log from
that launch. Builder launches write `logs/game-*.log` in the build's working
directory; native app launches write `logs/launch-*.log` in the game data
directory. Development runs use `runs/<timestamp>/console.log`. Builder and
launcher logs rotate on launch, retaining up to eight recent logs per source,
with a seven-day age limit and a 128 MiB budget for closed logs.

The `[window] startup focus` and `[input]` lines separate window activation
from input routing. `event-loop-ready` records focus after the first event
pump; later `focus-gained`/`focus-lost` lines include elapsed milliseconds.
`first-key-down` and `first-mouse-button-down` confirm events reached the game.
These messages record state only, not typed text or key values. A zero
`keyboard-focus` at startup can be temporary; compare it with later events.

In **Auto**, an active selected controller takes precedence over the keyboard,
including menu hotkeys. A merely connected idle controller does not.
`key-down suppressed by gamepad activity` identifies this case. Selecting
**Keyboard** under Controls bypasses controller arbitration; if the menu is
inaccessible, set `input_device = Keyboard` in `settings.ini` with the game
closed. When the log reports `gamepads=0`, this suppression cannot be the cause.

Startup requests focus once; the window manager decides whether to grant it.
On macOS, fullscreen startup first waits for the pending window transition
using SDL's bounded synchronization so activation does not race the animation.
The status also records `paused`, `inspector`, `inspector-selection`, and
`inspector-owns-pause`. A saved scene-inspector toggle leaves click-to-inspect
armed at startup, even with debug settings hidden. Selecting a point pauses
gameplay and logs `inspector-selected`; right-click clears it and logs
`inspector-cleared`. Esc/F1 remain available while inspecting. With **Show debug settings**
enabled, F3 turns the inspector off and saves that choice. With the game closed, set
`scene_inspector = Off` in `settings.ini` for the same effect.
A recurring failure report should include the affected launch's log, whether
the animation continued, and whether clicking or switching away and back helped.

### Gamepad

The defaults follow the standard SNES-on-Xbox layout: South/East/West/North map
to B/A/Y/X, shoulders to L/R, Menu/View to Start/Select, and D-pad to D-pad.
The left stick also acts as the D-pad by default. **Controls → Devices** has
separate left and right stick deadzones. The left stick uses the same deadzone
in Action and SIM. Raise it if the angel moves or changes facing when you
release the stick. The right stick and triggers control the camera by default.
Open **Test sticks** on the Devices tab to see each stick’s live position
against its deadzone. Release both sticks to check for drift. When analog
angel movement is enabled, the ring shows its deadzone on the left stick.

**Controls → Devices → Controller rumble** is on by default. **Rumble
strength** starts at 70% and adjusts from 0% to 100% in steps of 5%.
Turning rumble off keeps the strength you chose.

- In Action, a sword hit gives a short pulse. A finishing blow gives a
  stronger pulse. Misses, sword beams and spell damage do not trigger it.
  Casting a spell gives one separate pulse. Taking damage gives a heavier
  vibration that scales with health lost.
- In SIM, the angel feels a light pulse as each arrow leaves the bow, even
  when the shot misses. Angel damage and miracles have their own feedback.
  Lightning gives a sharp pulse and earthquakes give a longer rumble.
- Controllers with both grip and trigger vibration feel the bow release move
  from the triggers into the grips. Other controllers use a standard pulse.
- On controllers with independent trigger vibration, the trigger on the
  side of a sword hit or an incoming attack vibrates more strongly. When
  the direction is unknown, both sides feel the same. Other controllers
  use standard rumble if available.

In simulation towns, **Analog angel movement** uses the left stick for free
movement angles and speed proportional to its deflection.
Movement follows the fixed map axes and does not rotate the world. The angel
keeps four facing directions. Hold fire to keep the current facing while
moving, and release fire to turn with the stick. The D-pad and keyboard retain
digital movement. Disable the setting to restore stick-as-D-pad movement in
towns. Input recording and replay currently use digital controls.

Set the *Gamepad* row to pick between several connected controllers; it names
each one, and *First connected* follows hotplug. If SDL does not recognise a
pad, drop a `gamecontrollerdb.txt` next to the executable (or in `assets/`)
and it is loaded at startup.

### Native SIM menu quick use

Enable **System → Game → Quality of life → Native menu quick use** to keep the
Original SIM menu's layout and navigation while shortening command activation.
It is off by default and works with native or enhanced rendering.

**Use** skips the optional miracle explanations and selection instructions,
going straight to the native question or action. Town/SP checks, Yes/No
questions, errors, item outcomes and follow-up dialogue still run normally.
**Describe menu item** runs the full original command flow, including its
explanation and subsequent confirmation. It defaults to **S / SNES X / Xbox Y /
PlayStation Triangle** and is remappable under **Controls**. Native cancellation
and return behavior is retained. The Modern menu keeps its separate read-only
Describe behavior regardless of this toggle.

### Modern SIM menu

Set **Towns → Scene → SIM menu → Modern** for the compact town command menu.
**Original** is the default. The modern menu works with native or enhanced
rendering, including when Town 3D itself is disabled.

Left/right selects a category; Down or Use opens its submenu. Up from the
first entry returns to the crossbar, and Back returns one level. Each category
remembers its selected entry. No or Back at a miracle confirmation returns
to that miracle in the submenu.

Use proceeds to the command's decision or action. **Describe menu item** reads
its explanation without using the miracle or offering. Describe defaults to
keyboard **S** or the top face button: **SNES X / Xbox Y / PlayStation Triangle**.
Remap it under **Controls**. The selected submenu or inventory row shows a
small angel beside the current binding. The hint hides while reading Help and
when Describe is unbound. Use advances the explanation; Back returns to the
same selection. Navigation supports keyboard and controller.

**Towns → Scene → SIM menu scale (%)** adjusts the dock, submenus, confirmations and
Message Speed selector from **50–100%** in 5% steps; the default is 50%.
Descriptions, follow-up dialogue and the HUD keep their own sizing. Native PiP
keeps its established size and position and may overlap the menu.

### 3D church interiors

Under **Towns → Scene**, enable **Simulation town 3D** and **Church interior
3D**, then choose **Listen** or **Take an Offering** in a town. The optional
interior shows a stone church and altar with soft lighting, dust and a view of
the surrounding terrain. People retain their original animated sprites;
dialogue, offering selection and controls work as usual.

**Church interior 3D** defaults to Off. Turn it off, or disable Simulation town
3D, to return to the original church graphics.

### Camera control

In diorama mode, 3D towns and 3D world navigation, the right stick orbits, the triggers zoom,
and R3 recentres. The mouse equivalents are right-drag, wheel, and middle-click.
All seven pad inputs are re-bindable; sensitivity, deadzone, and invert-Y are
configurable. Dynamic town orbit returns to its baseline on release.
In action stages, Free Cam keeps your orbit and zoom. As you approach an
edge, it shifts the view to keep the playfield on screen. If you zoom out
past the available playfield, the camera balances the space around it.
World navigation allows full-globe inspection in either town camera mode and
smoothly centers the planet while orbiting. Release returns the orbit to the
Palace travel direction; deliberate zoom-out keeps the centered framing until
you zoom back in or reset. These adjustments apply only to the current world-map
visit. When you descend into an action stage, the game clears manual zoom and
orbit and controls the camera through the fade.
Entering and leaving towns still uses the existing game menus.
Camera bindings do nothing outside these modes.

### Host actions on the pad

You can bind buttons to open settings (default L3), reset the camera
(default R3), pause, fast-forward and compare rendering. **Show debug settings**
also enables **Debug snapshot**, the gamepad equivalent of `F5`. This captures
memory and hardware state for inspection. Use the game's normal save system
to resume play. Old Load state bindings are inactive.

The comparison action also has a bindable keyboard row; it is
unbound by default on both devices. The pad also drives the settings menu using
your SNES bindings. Keyboard hotkeys for the other host actions remain fixed so
a bad rebind cannot lock a desktop player out of the menu.

### Steam Deck

Launched through Steam, Steam Input presents a standard pad and everything
works with the defaults. Launched from desktop mode, SDL's HIDAPI Steam Deck driver
is enabled at startup so the built-in sticks, D-pad, and face buttons are
picked up directly. Either way, L3 opens the settings menu.

On a detected Steam Deck, the default Auto setting uses Gamepad automatically.
Keyboard button events are ignored while a controller is connected, including
when it is idle, so Steam's desktop keyboard mappings cannot double dialogue
confirmations or menu movement. Controller taps still register individually.
Detection works for both LCD and OLED models, including desktop launches.

Choose Keyboard under Controls → Devices to use an external keyboard. Explicit
device choices are respected, and the saved Auto setting stays Auto. If no
controller is detected, keyboard controls remain available. Binding capture
and text entry also remain available.

On other computers, Auto accepts keyboard controls while the selected pad is
idle. Gamepad mode selects controller gameplay and menu navigation.

## Host hotkeys

These keyboard shortcuts are fixed during gameplay.

| Key(s) | Function |
|---|---|
| `Esc` / `F1` | Open or close settings. |
| `P` | Pause or resume. |
| `T` | Toggle fast-forward. The default is 8 game frames per rendered frame. Adjust the speed with `AR_TURBO_MULT`. |
| `F9` | Switch between **4:3 authentic** and **Widescreen full** when widescreen is available. **Show debug settings** adds **Widescreen raw** between them. |
| `-` / `+` | Decrease or increase the widescreen HUD scale by 0.25×. The first adjustment starts from the current game presentation scale. |

### Developer shortcuts

Turn on **System → Tools → Show debug settings** to enable these shortcuts.
Turning it off releases the keys for gameplay bindings. In the settings menu,
`F3` still opens item details. On the world map, `C` still takes priority for
travel when imported world content is available.

| Key(s) | Function |
|---|---|
| `F2` | Capture a PNG screenshot and binary dumps of WRAM, VRAM, CGRAM, OAM and high OAM. Works in the settings overlay too. |
| `C` | Capture the same diagnostic snapshot. Hold for repeated captures, which can create many files. |
| `F3` | Toggle the [scene inspector](#scene-inspector) during gameplay. |
| `F5` | Capture a hardware and memory snapshot for inspection. Use an in-game save to keep playable progress. |
| `F6` | Warp to the configured [level](#level-warp). |
| `D` | Cycle through Off, Diorama and Voxel 3D in action stages. |
| `Shift`+`D` | Capture the action stage's rendering layers on the next frame. |
| `Shift`+`F9` | Dump diagnostic state. |

For exact frames during replay, use `AR_SHOT_EVERY` or `AR_VRAMDUMP_GF`.

## The settings overlay

Press **Esc** or **F1** to open Settings, or press the assigned controller
button (left stick click by default). On touchscreens, tap **MENU**.
A short reminder appears at the title prompt until you open Settings yourself.
It uses your interface language and follows your Native or Enhanced text
settings. With **Button glyphs** enabled, it shows the assigned controller
button's icon when available. Keyboard and touch controls use text labels.
Automatic save setup doesn't count as using the shortcut.

The overlay is available from every game state. **Saves** is its first section,
with the game's Progress Log quill icon. **System** is the last regular
section and contains Restart and Exit. **Manual** appears when a manual is
installed. Each section remembers the last tab you visited.

| To adjust | Open |
|---|---|
| Window mode, resolution, screen ratio, anti-aliasing or Vsync | Video → General |
| Environmental and spell effects, depth of field or frame interpolation | Action → Effects |
| Action camera movement or camera reset | Action → Camera |
| Town rendering, voxel quality, church interior or SIM menu | Towns → Scene |
| Globe, terrain, world clouds or Sky Palace | Towns → World |
| Town shadows, lighting, particles or haze | Towns → Effects |
| Sound levels and enhanced music | Audio |
| Device, rumble, analog movement or camera sensitivity | Controls → Devices |
| Menu language, translation or text rendering | Language |
| Regional gameplay, artwork or music choices | Regions |

Some controls appear only when they apply. Select **Limit** for the refresh
rate to see the frame limit, **Custom** for voxel town quality to edit model
details, or **Modern** for the SIM menu to change its scale. Highlight an
unavailable graphics option to see which setting it depends on.

A gold circular arrow marks settings that require a restart. A reminder
stays visible until you restart or undo the changes. For **Graphics API**,
quit and relaunch the app. **Restart Game** keeps the same graphics device.

**Video → General → Reduced motion** turns off automatic camera tilt and
impact jolts in Action and Towns. You can still rotate and zoom manually.
Dynamic Cam still returns to center when you release the controls. Turning
Reduced motion off restores the reaction strength you set for each camera.

| Context | Controls |
|---|---|
| Navigation | Up/Down selects; `Z` (SNES B) or Return enters or runs |
| Settings | Up/Down selects; Left/Right changes; `Z` or Return toggles, edits, or runs |
| Text entry | Backspace edits; Return applies; Escape cancels |
| Defaults | `A` (SNES Y) restores the selected setting |
| Back/close | `X` (SNES A) returns to navigation, then closes; Escape or F1 closes anywhere |

Most tabs also end with `Reset <section> defaults`; pressing it twice restores
every tab in that top-level section, including hidden developer controls,
without changing other sections. Resetting Towns covers Scene, World,
Effects, Camera and the developer Light and Weather tabs together. Preset
settings return to the selected preset. Other settings return to their
built-in defaults.

The game and SNES input stay frozen until the overlay closes. Accepted setting changes are
written atomically to `settings.ini`; action rows are not persisted.

### Graphics presets

Open **Video → General**, **Action → Scene**, or **Towns → Scene**.
The first row, **Graphics preset**, changes both Action and Simulation.
New installs start on **Classic**. If you already have settings, they stay
in place under **Custom** until you choose a preset.

| Preset | Action | Towns and world |
|---|---|---|
| Classic | Original 2D artwork and effects | Original 2D towns and world map |
| Enhanced | 2D with environmental effects, spell lighting and particles | 2D with HD town backgrounds and HD Mode 7 |
| 3D Low | Layered Diorama with a skybox | Performance towns, simplified globe and lighting |
| 3D Medium | Voxel 3D with FXAA and rim lighting | Performance towns, connected globe and ground shadows |
| 3D High | Voxel 3D with SMAA, depth of field and soft shadow blur | Balanced towns, soft shadows and volumetric palace clouds |
| 3D Ultra | Voxel 3D with the trailer's skybox, lighting and supersampling | Quality towns with full globe detail and lighting |

Enhanced and all 3D presets use installed HD artwork when available. Voxel
stages use Diorama in rooms without voxel models. Supersampling needs a fixed
render resolution above the viewport size.

Gray settings match the preset and can still be changed. A changed setting
lights up and the preset gains an asterisk, for example `3D High*`. Highlight
the changed row to see the preset’s original value.
An asterisk on a tab such as `Effects*` shows where to find changed settings.
Reset a single row to return it to the preset. Confirm the marked preset
or select it again on touch to restore all its graphics settings. The
asterisk disappears once every value matches.

**Custom** holds one personal graphics setup. Switching away from a modified
preset or reapplying it saves your adjustments here, replacing the previous
Custom setup. You can try any number of unmodified presets and return to
Custom, even after closing the game. If you have no saved setup yet, Custom
starts with your current graphics. Edits you make in Custom update that setup.

Resolution, screen ratio, pixel aspect, HUD, fonts, town menus, camera
controls, CRT filters, frame interpolation and gameplay choices stay as you
set them. To match the trailer's framing, choose **16:9** and **Square pixels**
separately.

### Action 3D modes

Under **Action → Scene → Action 3D**, choose:

- **Off** — flat action-stage rendering.
- **Diorama** — the default when enabling Action 3D, with separated layers using
  the saved BG depth and layout policies.
- **Voxel 3D (WIP)** — work-in-progress modeled environments in supported
  rooms, adding connected walking surfaces, recessed scenery and depth for
  selected native objects while retaining the original artwork and gameplay.

Switching to Diorama restores the modeled rooms' saved BG policies. Room
authoring settings are preserved for Voxel 3D. Lighting and particles retain their
separate controls. Existing `diorama_mode = On` or `1` settings select Diorama;
choose Voxel 3D (WIP) explicitly to enable the modeled environments. With **Show debug settings** enabled,
`D` cycles through all three modes.

In **Action → Scene → Background mode**, choose **Plane** for a
scrolling background or **Skybox** to fill the view as the camera tilts.
All 3D presets use **Skybox**. Enabling **System → Tools → Show debug
settings** adds **Plane + skybox**. Both modes that draw the scrolling plane
automatically draw the original backdrop behind it, so transparent tiles
show the stage's intended colour. **Skybox** omits the backdrop.

### Death Heim final battle

With **Action → Scene → Action 3D** set to **Diorama** or **Voxel 3D**, and **Environmental effects** enabled,
room `07:08` enhances its original nebula artwork. The native blue and
magenta ribbons, stars, black space, wave animation and layer geometry remain.
Bright filaments receive a soft coloured glow and a modest colour/contrast
adjustment. Their projected light also illuminates the player and enemies.
Sprites, projectiles and the HUD retain their original artwork.

The glow and drifting coloured dust follow the same **Environmental effects**
setting as other action rooms, including animation, pause and room fades.
Turning environmental effects off restores the ordinary native rendering. The
separate completion-scene preference remains independent. The nebula uses
the selected skybox, layer and camera settings; no generated backdrop or floor
is loaded. Unsupported renderers retain the native scene.

In the action editor, select **Death Heim · Room 8**, open **Shared renderer**
and enable **Environmental effects**. Under **Settings → Native nebula glow**,
adjust glow strength, spread, highlight threshold, saturation, contrast and
fighter illumination. Player and enemy receivers can be enabled independently.
Shift-click a value to restore its default, or reset the whole material.
Save project includes the `native-bloom` definition in `diorama-layers.ini`.
The preview switch does not erase authored values. The player preview, aspect
ratios and camera orbit use the same renderer as the game.

### Death Heim completion scene

Set **Action → Scene → Action 3D** to **Diorama** or **Voxel 3D**. The **Death Heim completion scene**
switch in the same tab replaces room 1 B's native background with a bright
ocean and opening in the clouds. It applies its own backdrop and enclosure
while active, with any **Background mode** setting. Your saved background and shoebox
preferences remain unchanged. Town 3D and World 3D can remain off.

All completion effects are enabled by default. Turn off **Death Heim completion
scene** to return to the native completion artwork with your normal Diorama
settings. With the scene enabled, you can adjust its individual effects
directly below the switch. Disabling the scene hides these controls and
retains their values in `settings.ini`.

| Effect | `settings.ini` key |
|---|---|
| Ocean waves | `death_heim_completion_waves` |
| Sun glints | `death_heim_completion_sun_glints` |
| Pixel water detail | `death_heim_completion_pixel_water` |
| Heavenly clouds | `death_heim_completion_clouds` |
| Light shafts | `death_heim_completion_light_shafts` |
| Cherubs | `death_heim_completion_cherubs` |
| Floating feathers | `death_heim_completion_feathers` |
| Platform water effects | `death_heim_completion_platform_details` |
| Golden rim light | `death_heim_completion_rim_light` |

The original platform, hero, text, music timing and ending pace are preserved.
Room 1 A's faces and room 1 B's completion scenery switch during the original
black fade. In the action editor they have separate scenery, depth, framing and
background policies. Room 1 B's browser preview shows native artwork; view the
enhanced ocean scene in game.

### Authentic/enhanced comparison control

Bind **Compare rendering** in **Settings → Controls**. A short click toggles
between the player's current enhanced presentation and an authentic view. A
long hold toggles an enhanced-priority comparison with the authentic view inset
as picture-in-picture. Releasing the hold leaves PiP active; another long hold
returns to the unchanged base view, while a short click exits PiP and switches
base views.

Choose **Settings → Video → General → PiP corner** to place the inset in the
bottom right (the default), bottom left, top right or top left. The inset
stays in the selected corner across scenes and menus.

On desktop, **PiP separate window** opens the authentic comparison in its own
resizable window. Drag it to a second monitor, then enable **PiP fullscreen**
to fill that monitor independently of the main game window. Double-click the
separate window to toggle fullscreen, or press **Esc** there to leave
fullscreen. Closing the separate window returns PiP to the inset. The same
long-hold comparison control opens and closes both forms of PiP, and a short
click still switches base views.

The placement preferences are saved as `picture_in_picture_corner`,
`picture_in_picture_window` and `picture_in_picture_fullscreen` in
`settings.ini`. The comparison itself still starts off each session.

The authentic view is the ROM's complete 256×224 PPU composition and native SPC
audio. It bypasses widescreen, diorama/town 3D, HD replacements, other enhanced
host graphics effects, enhanced music replacements, and the dialogue-blip mute.
Action stages render it as a second native-geometry PPU pass with independent
BG1/BG2 raster camera phases and native world-sprite framing; fixed HUD sprites
remain screen-relative. The scanout is armed while either comparison binding is
configured or a comparison view needs it, and otherwise remains dormant.
CRT is an independent output treatment rather than part of the enhanced game
renderer. The player's current CRT configuration applies to the main game
window, including authentic mode and the PiP inset. The separate comparison
window shows the clean authentic image without CRT effects and retains native
help text. Both forms of PiP keep the enhanced audio. Host master volume and
output device settings still apply in every view.

This is a session-only presentation override: it does not edit any video or
audio setting, it carries between action and simulation modes, and it resets to
enhanced on every launch. Gameplay QoL settings, cheats, and all other
non-graphics/audio options continue to apply. The transition briefly freezes
gameplay and audio, using the same host-owned pause behavior as the settings
overlay. In widescreen action stages the authentic view has its own native
camera framing so the player stays tracked independently of the extended view.

Restart Game and Exit Desktop live at the end of System → Tools. Both flush
`settings.ini` and battery SRAM through the normal shutdown path; restart then
reloads the game and active save in the same process and window. Switching or
importing a save uses this same reset path. Audio and game state are rebuilt;
the window stays open.

**Show debug settings** (System → Tools) adds **Widescreen raw** to
**Video → General → Render profile** and the `F9` cycle. It widens the view
without scenery or object corrections. Turning off debug settings keeps
your current profile until you select another one.

The same switch reveals the developer-only rows, including the
camera position and projection values, detailed town lighting and weather,
individual rendering stages, widescreen flags and the scene inspector.
It also reveals **Take snapshot** under **System → Tools**. This saves a
screenshot and diagnostic data, just like `F2`.

With debug settings and Action 3D enabled, **Action → Scene** lets you
isolate BG1, BG2, sprites and BG3/HUD or turn off **Edge margin fix**.
Turning off debug settings restores all four layers and the edge repair
during play. Your diagnostic choices return when you enable debug settings
again. **Flat HUD** remains available independently.
For scripted tests, set `AR_SHOW_DEBUG_SETTINGS=1` to activate saved layer
overrides, `AR_DIORAMA_MARGIN_FIX` or `AR_INTERP_SOURCE_RATE`.

The standalone [action editor](../tools/action_editor/README.md#background-policy)
provides saved **Background policy** controls for each room and BG. It shows the
planner's defaults, previews fill/motion/extent and row-band overrides, and draws
policy guides on the map. **Apply policy** commits an undoable edit; **Save project**
stores it with tile edits in `diorama-layers.ini`. These room policies apply with
Diorama enabled and are shared across terrain variants. For Death Heim room 3's
BG1, **Use painted scenery (disable fill)** removes the mirror fill so authored
tiles can supply the surrounding scenery.

The developer-only **Layers → BG Extents** tab authors action-stage background
policies. Select BG1 or BG2, then edit its role, source, edge strategy, motion,
or per-side caps. Each layer supports up to four non-overlapping row bands with
independent anchoring, row range, fill strategy, motion, and horizontal cap.
Open a band before editing it.

- **Ignore side bounds** and **Ignore vertical bounds** temporarily bypass the
  selected layer's Diorama guides. Canvas, finite-world, and edge-strategy limits
  still apply.
- **Apply draft** enables the live A/B. **Extent guides** draws BG1 in cyan and
  BG2 in orange. **Print draft** writes the resolved plan to the run log.
- `Y` restores the selected row's canonical value.
- Drafts start disabled, reset on room changes, and never modify
  `settings.ini` or `diorama-layers.ini`.

Mixed screen/world bands must remain disjoint throughout the room's camera
travel. Invalid edits report normal limit feedback and leave the canonical room
policy active.

Corrected action-wide modes automatically keep the requested view within finite
BG1 dimensions when it fits. The correction is disabled in 4:3, Wide Raw,
`AR_ACTION_BG_HLE=0`, and scenes without a finite playfield canvas. If an axis
cannot fit safely, it keeps the game's native bounds. `AR_WS_ACTION_CAMDBG=1`
logs the decision.

### The overlay's artwork

At startup, the overlay decodes ActRaiser's dialog font and Sky Palace frame
from the user-supplied ROM. Host-authored fallbacks are used if those assets
cannot be decoded. No ROM-derived graphics are committed.

## Display and scaling

Screen ratio offers 4:3, 16:9, 16:10, Stretch, and Auto. Ratio, pixel aspect, render profile,
renderer path, render resolution, window mode, stretching, HUD/menu scale, and
widescreen policy changes apply live.

**Stretch** fills landscape displays. In portrait and square windows it uses
the same framing as **Auto**, preserving sprite and background proportions.
On an upright Android device, the game adapts to the upper half of the display
and touch controls use the lower half. Rotating back restores landscape Stretch.

**Auto** fits action stages, world navigation and simulation towns to the
window's drawable aspect ratio, respecting the selected CRT or square pixel
aspect. Wider windows reveal extra columns; taller windows reveal extra rows,
up to 120 columns or 64 rows per side.
Resizing recalculates the view, including while paused. The status HUD stays
at the top; title and pause cards stay aligned with the original game frame.
Unavailable action room rows remain blank. Classic towns show extra terrain
above and below the original view, keeping the camera within the map bounds.
Projected 3D towns and 3D world navigation draw extra rows from their 3D scenes.
The classic Mode 7 world map and Sky Palace keep their native height. Title screens and cutscenes retain their original framing.
In flat and 3D action stages, Auto caps the game view at 16:9 and adds side
bars on wider displays. Manual 3D camera controls still adjust zoom and pose.
Returning to a fixed ratio restores its saved render-profile settings.

**Render resolution** defaults to **Native**, or **720p** when the low-end
profile is active. Fixed presets cap the game
image at 480p, 540p, 720p, 800p, 900p, 1080p, 1440p, or 2160p. Width follows
the fitted game view. At 720p, a 16:9 view renders at 1280×720 and a 16:10
view renders at 1152×720. This applies to flat rendering, action 3D, towns,
and world navigation. Flat HUD and menus use the drawable resolution.

In Windowed mode, selecting a preset sizes the window to that resolution
where it fits on the display. You can still resize the window. A smaller
game area renders at its available size. Fullscreen uses the display's
current mode. Native window sizing still reads the saved `window_scale`
value. The separate **Voxel edge quality** setting controls edge treatment
in 3D towns.

Under **Video → CRT**, **CRT resolution** defaults to **Match game**. Select
**Native** to apply the full effect at the window's drawable resolution, or
set a fixed CRT resolution independently of the game resolution. Higher
CRT resolutions preserve finer scanline detail and use more GPU time.
The phosphor mask follows the window's pixel grid at every setting.

**Video → General** has two filters that work without an HD artwork pack.

- **HD Mode 7** is off in Classic and on in Enhanced and the 3D presets. It samples the
  original artwork on a finer grid to smooth rotation
  and zoom on the title screen and classic world map. The game uses GPU
  sampling when supported and falls back to the CPU renderer as needed.
  **World navigation 3D** uses its own filtering.
- **HD town backgrounds** is off by default. It uses Scale2x to smooth diagonal
  edges in classic town scenery while leaving sprites and text sharp. It applies
  when **Simulation town 3D** is off.

Your choices are saved independently and take effect again when you return
to each classic view.

**3D supersampling** lets a fixed preset render above the game viewport size
and downsample the scene. On a 1280×800 display with a 16:10 view, 1080p
renders the 3D scene at 1728×1080. Higher presets use more GPU time.

**3D anti-aliasing** offers **Off**, **FXAA**, and **SMAA**. FXAA uses a single
pass. SMAA 1x uses three passes to smooth diagonals and preserve corners.
Both work at Native or before upscaling a lower resolution, and run before
the flat HUD and menus. Active supersampling uses its own downsampling
filter. Anti-aliasing and supersampling default to Off.

*Refresh rate* is Vsync (timed by
the SDL renderer), Uncapped (vsync off with a soft 2× nominal-display-refresh
cap), Limit with a chosen target FPS, or Unlimited (vsync and host presentation
throttling off). The optional *FPS counter* reports completed host presents in
the top-right; use it with Unlimited to measure maximum rendering throughput
rather than emulation ticks. Presentation cadence is independent of the optional frame-interpolation
effect, so disabling interpolation does not force Vsync, Uncapped, Limit, or Unlimited
back to the game's native tick rate. In 3D action mode, interpolation estimates
motion between consecutive captured layer images and generates intermediate
pixel frames; it does not alter the game's 60 Hz logic or require reconstructed
SNES object state. **Interpolation source test** appears only with both
frame interpolation and **Show debug settings** enabled. Turning debug settings
off restores **Native 60 Hz**. **Test 30 -> 60 Hz** is a diagnostic slow-motion mode. In
3D action stages it deliberately advances game logic at 30 Hz while the host
continues presenting at the selected refresh rate, making one generated
midpoint visible between every source pair on a 60 Hz Vsync display. It is not
a gameplay mode and does not attempt to request an unsupported half-rate Vsync
from SDL.

`AR_MENU_SCALE=0` (the default, displayed as **Auto**) chooses the largest
quarter-step content scale that preserves the settings layout in the complete
window. The overlay always covers the renderer's real output resolution and
aspect ratio rather than inheriting the game's presentation viewport. `100`
makes one font-art pixel one host-output pixel; values through `800` enlarge
the font, selector, spacing, and panels independently from both the game
framebuffer and `AR_HUD_SCALE`.

In widescreen-full mode the action/simulation HUD is composited as a host
overlay after the game framebuffer is upscaled. `AR_HUD_SCALE=100` makes one
SNES HUD pixel one output pixel vertically, while `AR_HUD_SCALE=0` (the
default, displayed as **Match game**) preserves the normal game-sized HUD.
Values are percentages from 25 through 400 and can also use an `x` suffix,
such as `AR_HUD_SCALE=2.5x`. Authentic 4:3 and widescreen-raw remain untouched
comparison paths and keep the HUD inside the SNES framebuffer.

## Audio

For **sound effects only**, open **Settings → Audio** and set **Music volume**
to **0%**. Leave **Enable audio** on and set **Master volume** and
**Sound effects volume** to audible levels. This mutes both the original
soundtrack and replacement tracks. Turning off **Enhanced music** alone
switches back to the original soundtrack.

Audio frequency is a three-choice 32.04/44.1/48 kHz row. It and audio buffer
size retain the restart marker because they require reopening SDL's audio
device. The actual opened device rate feeds a continuous resampling boundary;
SPC, enhanced OGG, and MSU-1 sources therefore retain the same pitch and tempo
at every preset and callback-buffer size.

Audio controls are live descriptor-backed settings. They can be set in the
config's `AR_*` bridge or changed through the settings overlay:

| Key | Effect |
|---|---|
| `AR_AUDIO_VOLUME=<0..100>` | master output volume (default 100); scales the final music/SFX/MSU-1 mix |
| `AR_MUSIC_VOLUME=<0..100>` | music volume (default 100); scales authentic SPC songs and enhanced OGG music without changing SFX |
| `AR_SFX_VOLUME=<0..100>` | sound-effects volume (default 100); scales native event and ordinary effects without changing music |
| `AR_EXTENDED_AUDIO_CHANNELS=1` | enables the restart-class 40-voice mode; all eight song voices remain active while queued native effects use 32 independent virtual voices |
| `AR_DIALOG_BLIP=0` | mutes only the per-character Sky Palace dialogue sound; other uses of the same sound/event ID remain active |
| `AR_MUSIC_REPLACEMENTS=0` | disables enhanced manifest-driven music replacement (default on, inert without audio files); toggling live immediately hands the current song between OGG and the authentic SPC sequencer |

For an automated live probe without the overlay, use for example
`AR_SETTING_SET=audio_master_volume=25`; the scheduled settings mechanism
applies it through the same registry callback the menu uses. Diagnostic action
probes use `key=run` (for example `save_state=run`) and may select a temporary
slot with `AR_QUICKSTATE_SLOT=0..99`.

With **Show debug settings** enabled, `F5` captures hardware and RAM for
inspection. Scripts can use `save_state=run`. The `load_state=run` command
rejects restores before changing memory. The snapshot format
does not restore the recompiled CPU, suspended game call stack, or host-owned
dialogue state. `AR_LOADSTATE` therefore fails startup explicitly instead of
silently starting a recording from the wrong state. For repeatable probes, use
an input recording and an isolated copy of a normal battery save. Battery-save
loading is unaffected.

The SPC driver's song tracks `$00-$0E` feed Music and effect tracks `$10/$12`
feed SFX before DSP summation. At 0% music volume or during replacement playback,
the mixer also mutes unclassified voices from the song sample bank until the
driver identifies their track. Both controls preserve sequencing and the shared
hardware echo; an existing echo tail decays naturally after a live change. At
100%/100% the native DSP uses its legacy integer mix path. Extended sound
channels retain that same classification and mixer. BRK/COP requests enter a
128-entry FIFO before the game's depth-one mailboxes, and the original SPC700
effect interpreter advances an isolated sequencer context for each allocated
virtual voice. Voices 8-39 therefore carry overlapping effects while physical
voices 0-7 remain dedicated to music. Exact duplicate posts from the same
producer in one game frame are deliberately coalesced. The game-facing audio
identities and controls are catalogued in
[Native audio channels](https://github.com/DerrickGold/ar-recomp/blob/main/docs/actraiser-1/snes-native-audio-channels.md).

Custom music (OGG streaming in place of SPC songs) is covered in
[Asset replacement](#asset-replacement-hd-art--music) below.

## Save slots

Open **Saves** to keep ten independent campaigns. Slot 1 adopts your
existing save. The highlighted slot is a preview; **Active** marks the campaign
the game currently uses. Each slot keeps its own regional rules, pending
regional choices, campaign history, randomizer recipe and enhanced player name.
Interface language, fonts, controls and other application preferences remain
shared.

The summary shows the saved character name, level, completed town acts, Death
Heim status and last save time. Older or externally changed saves use the file's
modification time, labeled **File modified (approx.)** in the details. Regional
differences compare the selected save with the active slot's **saved** choices.
With **Show debug settings** enabled, the randomizer page shows the recorded
seed, generator version and options. With it disabled, all randomizer details
and setup controls are hidden, including seed information in summaries and
confirmations. Existing campaigns and prepared games still restore their saved
recipes unchanged; fresh slots start as standard games. Left/Right or the page
bindings change pages; Confirm enters the details, Up/Down scrolls them, and
**F3 / SNES X** opens the full text. Back returns to the slot list.

When no saved campaign or prepared new game exists, choose a slot and confirm
**Start new game and restart** before play begins. Back lets you adjust settings
or exit through **System**. Closing Settings returns to the slot list until
setup is complete. You can also import an existing save through **Advanced**.
Older saves are automatically adopted into Slot 1. See
[Upgrading older saves](#upgrading-older-saves).

The slot list has a scrollbar, with **Advanced** at the bottom for the save
editor, import/export and storage format. Press **SNES Y** (default keyboard
**A**) anywhere in the list or its detail pane to open Advanced directly.
The footer shows your configured binding. Its header names the **active** slot
that these tools affect, even when another slot was being previewed. Import and
Apply ask you to confirm that target; Cancel is selected by default. Back returns
to the same preview slot.
**Prepared** means a new game has its regions and seed reserved but no saved
progress yet. Reopening it preserves that setup. Returning from a setup page
keeps the cursor on the control you came from.

To change campaigns, select an occupied slot, review its details, then Confirm
again on **Switch to this save**. The confirmation names the character and slot,
and defaults to Cancel. Accepting restarts the game with that slot attached; choose **Continue** at the title. Save current progress with
the normal **Progress Log** first: switching does not capture unsaved gameplay.

An empty slot opens **New game settings**. Choose starting regional rules and,
with **Show debug settings** enabled, Standard or Randomized. A randomized setup
copies the displayed options and seed. You can edit individual seed digits,
explicitly choose **New seed**, and adjust the copied options. These edits apply
only to this setup. **Start new game and restart** preserves the exact recipe
and opens the normal new-game/naming flow. Restarting before the first Progress
Log save retains the prepared setup. **Randomizer → Start new randomized game…**
opens the same flow at the first unreserved empty slot. If all ten slots are
occupied or prepared, the browser explains that no free slot remains.

**New slot format** chooses native SRAM or lossless INI for future slots.
Existing slots retain their own format. A missing or damaged occupied save is
shown as unavailable; it is never treated as an empty slot. A managed campaign
with a missing regional checkpoint also requires recovery instead of falling
back to legacy settings. Startup recovery
offers Retry, Return to previous slot, or Exit and preserves the save files.
Only one game process may own a collection at a time. Explicit diagnostic save
paths, recording/replay and headless runs use external saves and cannot switch
slots.

Every slot, including Slot 1, stores its native/INI save, companions, and prepared
new-game file together under `saves/slots/01` through `saves/slots/10`. Imports,
exports, and numbered backup directories are separate. Upgrading an older layout
copies and verifies the files before switching the collection index. Original
root saves and drafts are retained in `saves/legacy-layout`; conflicting files
stop migration without being overwritten. Existing historical backups remain
where they were; new backups and redevelopment recovery copies use the numbered
backup directories. Move the entire `saves` directory when moving a collection.

### Upgrading older saves

Close the game and back up its entire `saves/` directory before updating.
Rebuild into the same game folder with the newer Builder. The **game's first
launch** automatically imports the old save into **Slot 1**:

- `saves/save.srm` or `saves/save.ini` is adopted with its matching campaign
  and name companions. If only one format exists, that format is retained
  regardless of the new-slot preference. If both exist, the configured save
  backend selects the active one; both originals are preserved.
- If neither exists, the older `saves/actraiser.srm` is adopted and converted
  to the configured save backend if needed.
- The active files live in `saves/slots/01/`. Exact originals are retained in
  `saves/legacy-layout/`; conflicting or invalid files stop migration and
  report an error instead of overwriting data.

Choose **Continue** at the title screen to resume. You do not need to rename
files, convert them yourself, or use **Import save** for this upgrade. Keep
the backup until you have checked the campaign. Existing managed collections
also upgrade automatically while retaining their slots.

Automatic adoption only checks the game's selected data directory. To move
from another installation, use the desktop Builder's **Import previous
installation…** workflow first, or copy the complete `saves/` directory into
a fresh game data folder with the game closed. Older archive installs keep
their data under `utils/`; portable and per-user installations use different
[data locations](desktop-packaging.md#portable-and-per-user-storage). Once the data is
in the new location, the same first-launch migration applies. For moving a
single campaign into an existing collection, use **Import save** in the
[save editor](#save-editor) and review the active slot it will replace.

## Save editor

The **Save editor** stages changes without discarding unknown town-map data.
**Edit section** switches among Progress, Status, Magic, Items, and Scores. You
can edit town states, unlocks, player name, Master and Angel stats, message
speed, magic, items, and act scores.

For managed slots, each Apply action asks you to confirm the active slot shown
in the editor. Accepting authorizes that edit; no separate safety switch is
needed. Managed slots keep global boot overrides disarmed because those values
have no destination-slot identity.

When using an external diagnostic save, **Allow save edits** must be On for
Apply actions or session-only overrides at the next launch. Leave it Off while
browsing diagnostic saves.
Rows default to **Leave as-is**, so only values deliberately selected on any
page are written.

Save edits do not update the working values used by current gameplay. Choose
Continue at the title screen to load them into the game.

Then run one of these actions:

- **Apply for session** updates the live 8 KiB SRAM image but deliberately does
  not write disk. It remains session-only even if Restart/Exit is used; use it
  only when the current game flow can naturally return to the title screen and
  choose Continue.
- **Apply and save** first creates a timestamped backup (when Auto-backup is
  enabled), atomically writes the active backend, and updates live SRAM. This
  is the practical menu-testing path: run it, choose the top-level **Restart
  Game** action, then Continue. It also saves edits previously applied for the
  session. If an edit fails, the confirmation dialog shows the reason.
- **Apply and restart** saves the edits with the same backup protection, then
  restarts the game in this window. Choose Continue at the title screen to load
  the changes. If saving fails, the game stays open and shows the error.
- **Export campaign** opens a file picker for a new `.arsave` file, containing
  saved progress, regional settings and history, randomizer recipe/seed, and the
  enhanced character name. Unsaved gameplay is not included.
- **Export raw SRAM** and **Export raw INI** open a picker for a new `.srm` or
  `.ini` file. SRAM is for emulator interchange; INI is readable by tools.
  Both contain cartridge data only. Exports preserve existing files and show
  the destination after success.
- **Import save** opens a file picker for a campaign archive, SRAM or INI file,
  then asks you to confirm the chosen file and active slot. Cancelling does
  nothing. It replaces the confirmed active slot and restarts in the same window.
  A campaign archive preserves its
  settings and seed even when imported into a different slot or save format.
  Raw imports use matching companions when supplied; a native-only legacy
  import uses the legacy regional defaults.

Automatic backups preserve the previous saved campaign in a timestamped
`saves/backups/01/backup-...arsave` file (numbered by active slot) before the first
destructive edit or import in a session. To restore one, select it with **Import
save** while the intended slot is active. Keep backups until the restored game
is verified. Advanced keeps the slot list visible; Back returns to your previous
slot preview. Its tools always act on the named active slot.

The storage-format row chooses native SRAM or lossless INI for new slots.
Existing slots keep their format. INI files retain all 8192 raw bytes in
128 required chunks and add readable verified region fields; unknown terrain,
town state, fill history, and the ending marker are therefore preserved.
Malformed/truncated files never partially replace live SRAM, and every editor
mutation recomputes the game's ADD/XOR checksum. The field map was reconciled
against the USA-region adjustment in the
[game-tools-collection ActRaiser editor](https://github.com/RyudoSynbios/game-tools-collection/tree/master/src/lib/templates/actraiser/saveEditor)
and then checked against this project's WRAM map and save fixtures.
`tools/srm.py` provides `check`, `decode`, `diff`, `edit`, and cross-format
`convert` commands for the same format outside the game.

## Scene inspector

Enable **System → Tools → Show debug settings** to use `F3` during gameplay
or the toggle under **System → Inspector**. You can also launch with
`AR_SCENE_INSPECTOR=1`. The inspector setting persists across launches.
Hiding debug settings disables the shortcut and leaves the inspector setting unchanged.

Left-click the game viewport to freeze and inspect a frame. The panel reports
game mode, camera and PPU state, BG tiles and OAM sprites under the pointer,
palette and priority data, and VRAM addresses. The console receives the full
report, including manifest gates and `AR_TILE_CENSUS`-compatible hashes.

Drag the title strip to move the panel or the cyan lower-right grip to resize it.
Clicks in the report body pass through to scene selection. Right-click, F3, or P
clears the marker and releases an inspector-created pause; a manual pause is
preserved.

`screen` and `mode7` manifest planes are live today; the inspector identifies
hash-keyed `tiles` assets but labels that replacement plane as reserved until
the N-x renderer path is implemented.

**Dump scene assets** writes a frame-unique `scene_assets_*` directory beneath
the current run folder (`runs/latest/` points at it). It exports each complete
resident BG tilemap canvas as a transparent PNG, all 128 composed OAM entries as
a 16×8 sprite sheet, and a second OBJ sheet containing both name bases across
all eight palettes. That OBJ atlas includes animation cels loaded in VRAM even
when they are not the frame currently drawn. It also writes the complete CGRAM
palette sheet, raw VRAM/CGRAM/OAM/WRAM, and `metadata.json` with PPU registers,
layer bases/dimensions, and an index for every OAM slot. These are decoded from
resident PPU data, not cropped from the visible framebuffer.

## Cheats

`[Cheats]` section — registry-backed `AR_*` keys are staged as the config layer;
diagnostic-only keys are exported through the compatibility environment bridge.

Every registry-backed cheat can be changed from the settings overlay in any
game mode. Mode-specific cheats are saved and staged immediately, then begin
applying when their action or simulation engine becomes active.

| Key | Effect |
|---|---|
| `AR_INF_HP=1` | Restore full HP even when enabled after a hit. Values from 2 to 255 maintain a fixed amount. Switching off or clearing a stage removes excess HP. The game handles recovery during stage clear. Refills resume in the next action stage. |
| `AR_FREEZE_TIMER=1` | freezes the action-stage timer during play. After a boss defeat, the game converts remaining time into points and advances to the next scene |
| `AR_MOONJUMP=1` | Hold Jump to fly upward while you control the Master. Flight pauses during scripted sequences, including stage clear. Set `AR_MOONJUMP_SPEED` to change the default of 6 pixels per frame. |
| `AR_NO_KNOCKBACK` | **Off** (`0`) uses normal hits. **On** (`1`) allows damage and brief invulnerability after hits without recoil or hitstun. Fatal hits still kill. **Retro** (`2`) keeps the former constant invulnerability and flashing, briefly lifting protection to let spells start. |
| `AR_ALL_MAGIC=1` | Unlock all four spells in the equip menu and keep the current selection. The unlocks stay after disabling the cheat and can be saved. |
| `AR_MAGIC_CYCLE=1` | Press `M` while controlling the Master to cycle through learned spells, including the equipped one. Rebind it under **Settings > Controls**. A badge appears when armed. The European spell stack controls its own selection. |
| `AR_RANGED_SWORD=1` | Fire a sword beam and raise melee damage from 1 to 2. Disabling the cheat keeps any sword power-up earned in the stage. |
| `AR_INF_MP=1` (or `=<n>`) | Use temporary scrolls without spending your own. A value of 1 supplies 10 scrolls. Values from 2 to 255 set the temporary count. With the European Action spell stack, you still need to collect a spell, but casting keeps it on the stack. |
| `AR_INF_SP=1` | sim mode: infinite SP (miracle points), self-calibrating to your max |
| `AR_ANGEL_HP=1` | sim mode: infinite angel health, self-calibrating to your max |
| `AR_PIN=<8-hex-PAR>[,...]` | Apply raw Pro Action Replay codes every frame, including during stage clear. Pinning HP, lives or time can block progression. See `codes.txt` and [`ram-map.md`](https://github.com/DerrickGold/ar-recomp/blob/main/docs/actraiser-1/ram-map.md). |
| `AR_WARP=<region_hex><map_hex>` | sets the raw `$18:$19` target used by `F6` (default `0101`); use the verified table below |
| `AR_WARP_AT=<gameframe>` | fires the `AR_WARP` target automatically once the initialized game-frame counter reaches the value (the power-on `$5555` sentinel is ignored; headless runs can't press F6); same state caveats as F6 |
| `AR_TURBO_MULT=<n>` | game frames per rendered frame while `T` turbo is on (default 8) |

## Enhancements

Overlay section **System → Game**.

The menu separates repairs for original-game bugs from intentional quality-of-life changes.

**ActRaiser 2 Master** appears under **Quality-of-life improvements** after importing the
character from your own ActRaiser 2 (USA) ROM in the Workshop. It starts off;
enable it to use the winged Master's movement and sword moves in ActRaiser.
You can switch back during the same level. See the
[Workshop import instructions](builder-workshop.md#actraiser-2-master).

| Type | Key | Effect |
|---|---|---|
| Original bug fix | `AR_FIX_AITOS_EVENT_QUEUE=1` | prevents Aitos's northeast-mountain discovery from repeating the earlier “all monsters defeated” message when those events overlap. The repair is live and save-neutral; turning it off preserves the original-ROM behavior |
| Original bug fix | `AR_FIX_WINDMILL_WIND_STOP=1` | keeps every Aitos windmill stopped during the no-wind event, including windmills built after the event starts. Turning it off preserves the original behavior; this affects the enhanced town view only |
| Quality of life | `AR_FIX_BRIDGE_LIMIT=1` | bridges stop counting toward a town's 128-structure population cap: completed bridges migrate to a validated sidecar in spare battery-save space while keeping their map mark, rendered metatile, river crossing, and 32-person support. Retroactive on existing towns; persisted only by the game's normal save transaction and sticky once saved. Replaces the withdrawn v1 slot-reuse/lightning designs, which broke town redraws |
| Quality of life | `AR_TURBO_MULT=<n>` | turbo multiplier, 2–64 (default 8) |
| Quality of life | `AR_NATIVE_MENU_QUICK_USE=1` | enables **Native menu quick use** (default Off): Original-menu Use skips optional explanations; the Describe binding runs the full original command flow |
| Quality of life | `AR_REMEMBER_LAST_TOWN=0` | disables **Remember last town** (default On). Continue places the Sky Palace and native/enhanced world navigation over the last visited SIM town for that save. This remembers a location, not unsaved gameplay progress; recording/replay is unaffected |
| Developer diagnostic | `AR_BRIDGEFIX_DEBUG=1` | `[bridgefix]` log from the structure-system hooks: migrations/cleanup, bridge allocations, table-full events, and sidecar mark/render passes; `=2` also logs every structure allocation |

## Level warp

### Verified `AR_WARP` targets

The low byte is the game's raw map/sub-flow value, **not a uniform act number**.
For example, `0302` is not Kasandora Act 2. It is a valid room only after the
natural `0301` transition supplies its setup; using it as a standalone warp
loads invalid/garbage state. Kasandora Act 2 begins at `0303`.

| Region | Act 1 entry | Act 2 entry | Notes |
|---|---:|---:|---|
| Fillmore | `0101` | `0102` | |
| Bloodpool | `0201` | `0202` | |
| Kasandora | `0301` | `0303` | `0302` is a natural-transition room, not a standalone warp or Act 2 shortcut |
| Aitos | `0401` | `0404` | |
| Marahna | `0501` | `0504` | |
| Northwall | `0601` | `0605` | `0608` selects the boss map but is **not** a valid standalone visual baseline: from a non-action warp it leaves patterned/garbage CHR and self-exits. Reach the boss naturally from `0605` for acceptance. |
| Death Heim | `0701` | — | Boss-rush hub; verified end-to-end through every rematch and the final boss (2026-07-14) |

Set the target before launch, enable **Show debug settings**, enter a
transition-capable state, then press `F6`. An action-to-action warp is not a naturally observed transition and may
inherit timing/object state; reproduce suspicious gameplay behavior through
natural progression before classifying it as a game or widescreen regression.

Everything else in `dev-config.ini`'s `[Debug]` section is internal diagnostic
instrumentation for active bug-hunting. It is not gameplay-relevant, is off by
default, and is safe to ignore unless you are debugging the source checkout.

## Asset replacement (HD art & music)

Both systems use `game-assets/manifest.ini`. That file is LIVE and yours: the
builder writes to it, you can hand-edit it, and it is gitignored along with the
asset files. It is seeded from a tracked template
(`installer/internal/builder/assets/manifest.ini`, embedded in actraiser-builder
and vended as the release default) the first time the builder runs, and never
overwritten afterwards — so an upgrade cannot discard entries you added. A
replacement activates only when its named file exists; missing files are inert,
so a fresh clone keeps the authentic graphics and audio.

In a downloaded bundle, the same folder is `utils/game-assets/`.

### HD graphics (`[replace:<name>]` entries, files under `game-assets/hd/`)

Substitutes HD art for individual graphics via a declared plane: `screen`
(screen-locked elements like the title logo — any resolution, scales to the
output viewport) or `mode7` (canvas-space art rendered through the live Mode-7
matrix, so rotation/zoom/HDMA warps apply to the HD art). The builder's
**Assets** tab previews the included title treatment and installs or removes it
with one toggle, updating both title hooks in the manifest. Hand-authored packs
can still be mapped directly under `game-assets/hd/`. Toggled live by
`hd_replacements` / `AR_HD_REPLACEMENTS`. See the manifest header for the
plane, key, and gate options, or the [Workshop guide](builder-workshop.md)
for visual authoring.

### Music (`[music:<name>]` entries, files under `game-assets/audio/`)

Streams OGG Vorbis files in place of the SPC driver's songs — sound effects
stay authentic (the SPC driver keeps running; only its per-song instrument
voices are muted at the DSP). All 17 songs of the ROM's song table ship as
inert manifest entries (`audio/title.ogg` is the title theme). The builder's
**Assets** tab lists all 17 images, including entries whose titles have not been
established yet. Those appear as **Track NN**, after their song-table slot, with
their exact `[music:song-NN]` manifest identity and ROM source, so their
extracted preview can be auditioned and tagged without first encountering the
music in-game.
Browse to an Ogg Vorbis file and Save copies it to the path that slot's manifest
record already names — the same path the "drop a file with the matching name"
route uses, so the two ways of managing a replacement stay interchangeable and a
re-upload overwrites in place rather than leaving the previous copy behind. The
record itself is left alone, gain, loop and gate keys included, unless it names
no file yet. **Use original** deletes that file and keeps the record, so
dropping a file back at the same path re-engages the slot.

For side-by-side comparison, first supply the ROM on the **Build** tab, then
choose **Extract original-audio previews** on **Assets**. The builder's bundled
pure-Go audio-only emulator loads the original SPC700 driver and song/sample
images from that local ROM and creates 30-second stereo WAV previews. Each
track row then has separate **Original ROM** and **Selected replacement**
players; starting one pauses the others for a clean A/B comparison. The WAVs
live in the operating-system cache and are never added to `game-assets` or the
manifest. No browser SPC plug-in, system player, or network service is used.

For additional hand-authored slots outside the 17-entry table, whenever a song
starts without audio the console prints exactly what to provide, e.g.

```
[music] src=18:947F song=01 authentic — drop game-assets/audio/song-00.ogg to replace ([music:song-00])
```

Rename the `song-NN` entry/file in the manifest as you recognize each one.
Loops are
sample-accurate: set `LOOPSTART`/`LOOPLENGTH` Vorbis comment tags in the file
(the RPG Maker convention, so existing tagging tools work), or
`loop_start`/`loop_end` keys in the manifest entry; untagged files loop whole.
Per-entry `when =` gates (same grammar as the HD art entries) select
game-state-dependent variants of the same song. Selection is by specificity,
not file order: a gated entry beats an ungated one wherever each appears, and
an entry with no `when` is that song's catch-all. Order decides only between
two gated entries whose conditions overlap. The gate is sampled once, at song
start, so gate on state that holds for the whole song — `$18` (region) is
stable across an act, while `$19` (room) advances within one. Toggled live by `music_replacements` /
`AR_MUSIC_REPLACEMENTS`; `AR_MUSICLOG=1` adds verbose tracing (uploads, event
ids, mix peaks). The manifest header lists the available keys; the
[Workshop guide](builder-workshop.md) covers importing and assigning tracks.

Note the licensing angle before sharing packs: files ripped from the original
game (its soundtrack, its art) are copyrighted content and belong in the
gitignored asset directories only. The accompanying game license defines the
boundary between original project material and ROM-derived content.

## Manual page-turn geometry

The in-game manual uses painter-ordered geometry: SDL provides no depth test or
backface culling for the turning sheet. The bow is therefore constrained by two
invariants tested by the geometry suite: its depth is never negative, and depth
is monotonically non-decreasing from the hinge (`u = 0`) to the free edge
(`u = 1`). The renderer must emit the mesh column-major so later triangles are
also nearer triangles when the bowed sheet overlaps itself on screen.

For hinge angle `a` and normalized span `u`, the depth term is

```text
z(u) = sin(a) * [u/2 + A*sin(pi*u)*cos(a)]
```

The worst case approaches the hinge when `cos(a) = -1`. Since
`sin(pi*u) ~ pi*u` there, non-negative and monotonic depth require
`A <= 0.5/pi`. `kManualCurlLimitPermille` is consequently
`floor(1000 * 0.5/pi) = 159`; it is a derived bound, not a tuning value.
`kManualCurlPermille` remains at 70 for comfortable headroom. A freely rolling
curl would violate monotonic depth and would require silhouette-aware mesh
splitting rather than the current fixed draw order.
