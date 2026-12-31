# ActRaiser Recomp

**Play the full SNES ActRaiser campaign on your computer.** The Builder
recompiles the code from your USA ROM into a native game you can launch
directly. You can keep the original look, play in widescreen, or give the
action stages and towns depth with optional 3D views. An experimental Android
Builder also lets you build and play on your device.

[![Watch the ActRaiser Recomp trailer on YouTube](/assets/trailer-thumbnail.jpg)][trailer]

**[Download the Builder](https://github.com/DerrickGold/ar-recomp/releases)** ·
**[▶ Watch the trailer on YouTube][trailer]**

[Quick start](#quick-start) · [Features](#features) · [Quality of life](#quality-of-life) ·
[Project status](#progress-at-a-glance) ·
[Manual](docs/manual.md) · [Release notes](https://github.com/DerrickGold/ar-recomp/releases) ·
[Build from source](#build-from-source) · [AI disclosure](#ai-disclosure)

[trailer]: https://www.youtube.com/watch?v=KEVGI46ERSg

[![Total GitHub release downloads](https://img.shields.io/github/downloads/DerrickGold/ar-recomp/total)](https://github.com/DerrickGold/ar-recomp/releases)
![Downloads for the latest GitHub release](https://img.shields.io/github/downloads/DerrickGold/ar-recomp/latest/total)
![GitHub commits since the latest release](https://img.shields.io/github/commits-since/DerrickGold/ar-recomp/latest)

## AI disclosure

Multiple AI coding assistants have contributed to the tools, runtime,
debugging, and documentation under my direction and review.

The Builder translates the original game's code from your ROM on your
computer. That generated code stays out of this repository. The widescreen
renderer, 3D views, settings, and other additions are original project work.

### Reverse-engineering notes

The [research notes](docs/actraiser-1/README.md) describe how the original
game works. They contain no ROM-derived code and may help people working
on an independent decompilation.

## Progress at a glance

| Area | Status | Details |
|---|---|---|
| USA campaign | ✅ Playable end to end | Playtesting covered all six towns, all twelve acts, Death Heim, and the ending. |
| Action stage graphics | 🔵 Ongoing polish | Action stages in all six lands have their own environmental effects. Widescreen artwork, Diorama backgrounds and skyboxes, and Voxel rooms are still being refined, including Death Heim. |
| Desktop platforms | ✅ Major platforms tested | Windows, Apple Silicon macOS, and Steam Deck are playable. Builds are also available for Intel macOS and desktop Linux. |
| Android | 🟡 Experimental | Install the Builder APK and build on your device. Requires Android 10+, arm64, and Vulkan. Device coverage and performance still need extensive testing. See [Android setup](docs/android.md#installing-a-released-android-builder). |
| iPhone | 🟡 Experimental, source only | [Build your own copy on a Mac](docs/ios.md) with Xcode and your USA ROM. Tested in Simulator. Signing and play on a physical iPhone still need testing. |
| Localization | ✅ Available | Create and export translations in Workshop, then install and enable them in Manage Mods. See [Language packs](docs/language-packs.md). |
| Mod packs | ✅ Asset packs available | Install and choose music, instruments, title artwork, languages, and manuals in `.o2r` packs. Broader mod support is planned. See [Mod packs](#mod-packs). |
| Regional rules | 🔵 Ready for more testing | US, Japanese, and European rules are implemented. More playtesting across campaigns and settings combinations is needed. |
| Decompilation | 🟡 In progress | I'm rewriting parts of the game in code that people can read and maintain, with the goal of matching the original behavior. |
| ActRaiser 2 | 📋 Full campaign planned | You can already [import its Master](docs/builder-workshop.md#actraiser-2-master) from your own ActRaiser 2 (USA) ROM and play as him in the first game's stages. |
| Achievements | 📋 Planned | — |

My long-term goal is to make this the definitive way to play ActRaiser. I'm
working toward separating game timing from rendering so a handheld could draw
fewer frames without slowing down gameplay. I'd also like to let players
travel between the two ActRaiser worlds during a campaign. A randomizer that
swaps stages between games is an idea for later.

## Quick start

You need your own unmodified **ActRaiser (USA), revision 0** cartridge dump. The Builder
checks it before building. The download includes the build tools, and the
build runs offline on your computer. The [supported ROM checksums](docs/builder-workshop.md#supported-rom-checksums)
cover the USA game and all five optional ROMs.

<details>
<summary>How to identify the USA ROM</summary>

| Field | Expected value |
|---|---|
| Internal title | `ACTRAISER-USA` |
| Size without copier header | 1,048,576 bytes (1 MiB) |
| Internal checksum | `0x83DB` |
| SHA-256 | `b8055844825653210d252d29a2229f9a3e7e512004e83940620173c57d8723f0` |
| SHA-1 | `e8365852cc20178d42c93cd188a7ae9af45369d7` |
| CRC32 | `0xEAC3358D` |

</details>

### 1. Download and open the Builder

Get the download for your machine from [GitHub Releases](https://github.com/DerrickGold/ar-recomp/releases).
Extract ZIP and `.tar.xz` downloads to a writable folder. On Linux, make the
AppImage executable in your file manager's permissions or with
`chmod +x ActRaiserRecompBuilder-*.AppImage`. In the filenames
below, `<tag>` stands for the release tag shown on the download page.

| Platform | Download | Open |
|---|---|---|
| macOS (Apple Silicon or Intel) | `ActRaiserRecompBuilder-<tag>-macos-arm64-portable.zip` or `-macos-x86_64-portable.zip` | `ActRaiserRecompBuilder.app` |
| Windows (x64 or ARM64) | `ActRaiserRecompBuilder-<tag>-windows-x64-portable.zip` or `-windows-arm64-portable.zip` | `ActRaiserRecompBuilder.exe` |
| Linux x64, including Steam Deck | `ActRaiserRecompBuilder-<tag>-linux-x64.AppImage` | Open the AppImage. On Steam Deck, use Desktop Mode for a manual install. |
| Linux ARM64 | `ActRaiserRecompBuilder-<tag>-linux-arm64.AppImage` | Open the AppImage on Ubuntu 26.04 LTS or a system that meets the [Linux AppImage requirements](docs/desktop-packaging.md#linux-appimage-requirements). |
| Linux browser Builder fallback (x64 or ARM64) | `ActRaiserRecompBuilder-<tag>-linux-x64.tar.xz` or `-linux-arm64.tar.xz` | Run `./ActRaiserRecompBuilder.sh` in the extracted folder. It opens the Builder in your browser. |
| Android 10+ (arm64, Vulkan) | `ActRaiserRecompBuilder-<tag>-android-arm64.apk` | Install the APK, select your USA ROM, and build on the device. [Experimental Android setup](docs/android.md#installing-a-released-android-builder). |

Older releases label the Linux x64 AppImage `steam-deck`. Keep the portable
Builder beside its `.portable` file. On first launch, the Builder may take a
few minutes to check and prepare its tools.

<details>
<summary>Troubleshoot Builder startup</summary>

- [macOS Gatekeeper](docs/desktop-packaging.md#macos-gatekeeper)
- [Windows WebView2](docs/desktop-packaging.md#windows-webview2-runtime)
- [Windows Application Control](docs/desktop-packaging.md#windows-application-control)
- [Linux AppImage requirements and startup](docs/desktop-packaging.md#linux-appimage-requirements)
- [Windows Builder under Proton](docs/desktop-packaging.md#windows-builder-under-proton)

</details>

### 2. Choose a game folder and build

On first launch, use the suggested `ActRaiserRecomp` folder next to the
desktop Builder or choose a different folder. If the folder already contains
a playable installation, the Builder opens **Play**.
For a new installation, select **Choose US ROM…**, choose your original
ActRaiser (USA) ROM, then select **Build game**. You can explore Workshop
while the build runs.

The top bar includes **Play**, **Setup**, **Workshop**, **Manage Mods**, and
**Builder Settings** (the gear icon). Use Workshop to create content and Manage Mods to choose
what your game uses. Press **F8** or your controller's **Menu / Options** button
to switch to **Big Screen** for controller navigation. You can also build and
launch through [RecompLauncher](docs/desktop-packaging.md#recomplauncher).

![The Builder's setup guide after selecting a USA ROM, ready to build the game](/assets/builder-setup.webp)

### 3. Play

Select **Play ActRaiser** when the build finishes. You can also use the
button at the top of Workshop. To start the game directly, open `ActRaiserRecomp.app` on macOS, `ActRaiserRecomp.exe` on
Windows, or `ActRaiserRecomp.AppImage` on Linux and Steam Deck. On Windows,
keep the executable and the rest of the game folder together.

Press **Esc** or **F1** on the keyboard, or **L3** on your controller, to open
settings. See the [controls guide](docs/manual.md#controls) to change bindings.

<details>
<summary>See the Builder's Big Screen view</summary>

![The Builder's Big Screen menu, with the extracted world above the clouds beside Play and Manage Mods](/assets/builder-big-screen.webp)

</details>

### 4. Update or import an existing installation

Open **Builder Settings → Check for updates** to find newer downloads.

> [!IMPORTANT]
> Close the game and back up your `saves/` folder before rebuilding.

Open the newer Builder and choose your existing game folder. It compares your
game with the release bundled in that Builder. Select **Rebuild now** to use
your saved ROM, or **Review rebuild** to select it again. This check works
offline; **Check for updates** is how you find newer downloads.

Your saves, settings, language packs, and custom assets carry over. If the update
replaces bundled Diorama scenery, it keeps a backup of your previous edits.
For per-user macOS or Linux installs, replace the generated app and keep your
existing data folder.

If you'd rather rebuild later, choose **Dismiss** or **Play existing build**
when prompted. **Builder Settings → About and updates** shows both the Builder
version and the version used to build your game. See the
[update and rebuild guide](docs/builder-workshop.md#building-and-updating).

After rebuilding, **Manage Mods → Review legacy customizations…** can move
compatible music assignments, title artwork, and manuals into `.o2r` packs.
The review explains what will move and keeps backups. You can choose **Later**
to keep your current setup. See [moving legacy customizations](docs/builder-workshop.md#move-legacy-customizations-to-manage-mods).

If you're moving from another installation, use **Import previous
installation…** in the Builder before you launch the game. On first launch,
the game checks its selected data folder for older saves. It imports an old
save automatically into **Slot 1** and keeps the original files in
`saves/legacy-layout/`. Choose **Continue** to resume. See
[Upgrading older saves](docs/manual.md#upgrading-older-saves).

### 5. Keep the game after building

You can keep playing without the Builder. To move a portable game, copy the
whole game folder, including any `.portable` file. On macOS or Linux, copying
just the game app or AppImage without that file uses per-user storage. Copy
your saves and settings separately if you're switching storage modes.
See [where your game stores its data](docs/desktop-packaging.md#portable-and-per-user-storage).
The game you build contains data from your ROM and is for your own use.

## Features

### Graphics presets

Open **Video → General → Graphics preset** to set up Action and Simulation
together. Choose **Classic** for the original 2D look, **Enhanced** for 2D
with lighting and particles, or one of four **3D** levels. **3D Ultra** uses
the graphics settings shown in [the trailer][trailer]. You can still adjust each effect individually.
**Custom** remembers your last personal setup when you switch presets.
[Compare the six built-in presets](docs/manual.md#graphics-presets)

Turn on **Video → General → Reduced motion** to stop automatic camera tilt
and jolts in Action and Towns. You can still rotate and zoom manually, and
Dynamic Cam returns to center when you release the controls.

### Widescreen

See more of the stage at 16:9 or 16:10. The game draws beyond the original
screen edges, so backgrounds still scroll at different speeds and enemies
can appear in the extra space. **Auto** fits the view to your window. In
action stages it adds side bars on displays wider than 16:9.

With widescreen set up, press `F9` to switch between original 4:3 and full
widescreen. **System → Tools → Show debug settings** adds raw widescreen
to the cycle for comparing the scenery and object corrections.
[Display shortcuts](docs/manual.md#host-hotkeys)

![Bloodpool Act 2 in original 4:3 and expanded 16:9](/assets/widescreen-comparison.png)

### Diorama and Voxel 3D for action stages

<a name="diorama-3d-for-action-stages"></a>

Open **Action → Scene → Action 3D** to choose how the stages look:

| Mode | What you'll see |
|---|---|
| **Off** | The original flat view. Widescreen still works. A fresh installation starts here. |
| **Diorama** | Backgrounds and sprites sit on separate layers. The camera can tilt and pull back to show the space between them. |
| **Voxel 3D (WIP)** | Supported rooms have modeled floors, ramps, doorways, and selected objects. They keep the original artwork and gameplay. Other rooms use Diorama. |

**Dynamic Cam** is the default camera for 3D and moves with the action.
**Free Cam** lets you orbit and zoom, and keeps the room centered when you
zoom far out. Switch back to Diorama to use your saved background and layer
settings. See [Action 3D modes](docs/manual.md#action-3d-modes).

Voxel scenery across the six lands includes shaped terrain, recessed walls,
rounded tree passages, and water surfaces. Mist and other environmental
effects follow the modeled space. Room preparation runs in the background
while settings remain responsive. Room-by-room visual polish is ongoing.

![Voxel 3D in Northwall Act 1, with a sloped ice bridge and icicles hanging from the cave ceiling](/assets/voxel-northwall.png)

**Voxel 3D** in Northwall's ice caves.

![Aitos Act 2 with separated layers and the moving Diorama camera](/assets/gameplay-diorama.gif)

**Diorama** in Aitos Act 2.

In Diorama and Voxel 3D, turn on **Environmental effects** to add glow and
drifting dust to Death Heim's final battle. The **Death Heim completion scene**
setting under **Action → Scene** adds an ocean vista to the ending and works
with any skybox setting. [Death Heim visuals](docs/manual.md#death-heim-final-battle)

### GPU and CRT effects

Many **Environmental effects** work in both flat and 3D views. Watch mist drift
over Bloodpool's marsh, lava light the rock in Aitos, and snow blow across
Northwall. Some effects use the 3D view, including Northwall's aurora and the
extra lava bubble animation in Aitos. See the
[stage guide](docs/actraiser-1/action-environments.md).

Use **Action spell lighting** and **Action spell particles** to adjust magic
effects separately from the scenery.

In **Video → General**, use **Render resolution** to choose **Native** or
a preset from **480p** to **2160p**. **3D anti-aliasing** smooths jagged edges:
try **FXAA** for a lighter filter or **SMAA** to keep more detail around corners.
**3D supersampling** lets a higher preset draw above the size of the game view,
then shrink the image. It takes more GPU time and uses its own filter in place
of FXAA or SMAA while active. Both options start off and apply to 3D scenes,
leaving the flat HUD and menus alone. See [Display and scaling](docs/manual.md#display-and-scaling).

Under **Video → CRT**, you can add scanlines, curved glass, and a phosphor mask.
**CRT resolution** follows **Render resolution** by default. Choose **Native**
or a fixed CRT resolution to control the effect independently of the game.
Diorama also offers depth of field, rim lighting, and optional frame
interpolation for smoother motion on high refresh rate displays.

![Fillmore with scanlines, curved glass, and a CRT phosphor mask](/assets/crt-effects.png)

### 3D simulation towns

Tilt the town map and see hills, buildings, and bridges rise from the ground.
You can still place buildings and aim miracles in the tilted view. The optional
3D church shows the town through its windows during audiences and offerings.

![A tilted view of Aitos in simulation mode, with 3D buildings, cliffs, and waterways](/assets/sim3d-town.gif)

### 3D world navigation

Fly the Sky Palace over a globe with mountains, clouds, and the towns you've
built. You can turn the camera and zoom in for a closer look. The original menus
still handle travel and town entry. With **Sky Palace globe backdrop** enabled,
you can also see the globe behind the Palace pillars and menus.
See the [camera controls](docs/manual.md#camera-control).

![The Sky Palace flying over the globe](/assets/globe-travel.gif)

### Live authentic comparison

Bind **Compare rendering** under **Settings → Controls**. A quick press
switches to or from the original SNES picture and sound. Hold the button to see
the original picture as an inset while you keep playing in the enhanced
view. Hold it again to close the inset.

Under **Video → General**, you can move the inset to any corner. On desktop,
**PiP separate window** puts it in its own window. Resize it or make it
fullscreen on a second monitor. Close that window to return to the inset.
See [comparison controls](docs/manual.md#authenticenhanced-comparison-control).

![Fillmore Act 1 in two windows, with the enhanced game on the left and the original SNES view on the right](/assets/authentic-comparison-windows.png)

**Separate window.** Enhanced gameplay on the left and the original SNES view on the right.

<details>
<summary>See the picture-in-picture example</summary>

![The original 4:3 view inset over an enhanced widescreen stage](/assets/picture-in-picture.png)

</details>

### Quality of life

#### Gameplay and town menus

<details>
<summary>Boss rush, character switching, and town menu options</summary>

| Feature | What you can do |
|---|---|
| **Death Heim boss roster** | Before the final boss, fight the six Act 2 bosses, swap in the six Act 1 bosses, or take on all twelve. [Boss rush guide](docs/manual.md#death-heim-boss-rush) |
| **Death Heim boss order** | Shuffle the selected roster with a seed saved to your campaign. Find the controls under **Randomizer → Bosses** after enabling debug settings. [Boss order settings](docs/actraiser-1/randomizer.md#death-heim-boss-order) |
| **ActRaiser 2 Master** | Switch characters during an ActRaiser stage after importing the winged Master from your own ActRaiser 2 (USA) ROM. [Import instructions](docs/builder-workshop.md#actraiser-2-master) |
| **Remember last town** | Start over the last town you visited when you choose **Continue**. This is on by default. |
| **Bridge-free limit** | Keep completed bridges out of the 128-structure cap, including in existing towns. Bridges still let people cross and support 32 residents each. |
| **Native menu quick use** | Skip optional explanations when you choose **Use** in the original town menu. Confirmations and outcomes still play as usual. [Town menu guide](docs/manual.md#native-sim-menu-quick-use) |
| **Modern town menu** | Browse town commands by category and return to your last selection. Works in flat and 3D towns. [Modern SIM menu](docs/manual.md#modern-sim-menu) |
| **Describe menu item** | Use a rebindable control to read a command without using it in the modern menu, or run the full original flow when Native menu quick use is on. |
| **Town menu size** | Scale the modern town menu independently from 50% to 100%. |
| **Pause** | Press `P` or bind a controller button to pause and resume. |
| **Turbo multiplier** | Toggle fast-forward with `T` or a controller binding. Choose 2–64 game frames per rendered frame. The default is 8. |
| **Correct Aitos messages** | Prevent overlapping events from showing the wrong town message. |
| **Wind stops every windmill** | Keep newly built windmills still during Aitos's no-wind event in the enhanced town view. |

Find the boss roster, character switch, bridge limit, last-town option, quick
use, and turbo speed under **System → Game → Quality of life**. The same menu
has a section for fixes to the original game. [Enhancements](docs/manual.md#enhancements)

</details>

#### Controls and interface

<details>
<summary>Controller bindings, twin-stick shooting, and camera controls</summary>

| Feature | What you can do |
|---|---|
| **Rebindable controls** | Set keyboard and gamepad bindings separately. Keyboard bindings follow physical key positions when you change layouts. |
| **Gamepad selection** | Pick a connected pad or follow the first connected pad as devices are plugged in and unplugged. Use `gamecontrollerdb.txt` to add SDL controller mappings. |
| **Controller rumble** | Set vibration strength for sword hits, arrow releases, damage, spells and miracles. Controllers with independent trigger vibration can also indicate the side of a hit. |
| **Controller shortcuts** | Bind settings, pause, fast-forward, camera reset, and rendering comparison to controller buttons. |
| **Stick as D-pad** | Use the left stick for digital movement and adjust how far it must move before it counts as a direction. |
| **Analog angel movement** | Fly in any direction in towns, vary speed with the left stick, and adjust the angel's own deadzone. |
| **Twin-stick shooting** | Bind **Shoot up**, **Shoot down**, **Shoot left**, and **Shoot right** to fire independently of movement in towns. |
| **Camera controls** | Orbit with the right stick or right-drag, zoom with triggers or the wheel, and recenter with R3 or middle-click. Adjust sensitivity, deadzone, and vertical inversion. |
| **Free Cam framing** | Keep manually controlled action scenes framed near room edges and centered when zoomed out. [Camera control](docs/manual.md#camera-control) |
| **Steam Deck controls** | Use Steam Input or the built-in pad in Desktop Mode. L3 opens settings. [Steam Deck controls](docs/manual.md#steam-deck) |
| **Android touch controls** | Rebind the on-screen buttons. They hide when a physical controller is connected. [Android controls](docs/android.md#playing) |
| **Android menus with a controller** | Navigate the Builder and Touch settings layout without tapping the screen. [Controller navigation](docs/android.md#controller-navigation-without-touch) |
| **Settings overlay** | Open settings with `Esc`, `F1`, or L3, including after the ending. Changes save automatically, and you can reset defaults by section. |
| **Settings help** | Read descriptions and explanations for unavailable options. Press F3 or SNES X to expand a long description. |
| **In-game manual** | Install a manual pack or compatible PDF in Manage Mods and read it from the settings overlay. [Manual guide](docs/builder-workshop.md#install-and-share-manuals) |
| **Enhanced text** | Adjust font size, choose Crisp or Smooth rendering, or give enhanced text a low-resolution pixel look. [Language packs](docs/language-packs.md) |

See the [controls reference](docs/manual.md#controls) and the
[settings overlay guide](docs/manual.md#the-settings-overlay).

</details>

#### Saves and recovery

<details>
<summary>Campaign slots, save editing, transfers, and backups</summary>

| Feature | What you can do |
|---|---|
| **Ten campaign slots** | Preview character level, completed acts, and save time. Each slot keeps its own regional rules, randomizer setup, and character name. |
| **Campaign import and export** | Move saved progress and campaign settings between slots or installations with a complete `.arsave` archive. |
| **Raw saves** | Import or export SRAM for emulator use or lossless INI for tools. Choose either format when creating a new slot. |
| **Save editor** | Inspect and edit town progress, unlocks, character stats, magic, items, and scores. Confirm changes to the active slot before applying them. |
| **Automatic backups** | Keep a copy of the previous campaign before the first saved edit or import in a session when backups are enabled. |
| **Save recovery** | See when a slot's save is missing or damaged and use **Import save** to restore a backup. |
| **Restart in the same window** | Switch slots, apply save edits and restart, or restart from the menu. Save with the **Progress Log** before switching slots. |
| **Automatic import of older saves** | The first launch in an older data folder adopts your save into Slot 1 and keeps the originals. [Upgrading older saves](docs/manual.md#upgrading-older-saves) |

See [Save slots](docs/manual.md#save-slots) and the
[Save editor](docs/manual.md#save-editor) for details.

</details>

#### Display

<details>
<summary>Resolution, edge smoothing, and comparison windows</summary>

| Feature | What you can do |
|---|---|
| **Graphics presets** | Set up Action and towns together with Classic, Enhanced, or four 3D quality levels. |
| **Custom graphics setup** | Switch between presets and your saved Custom setup. See which settings you changed and reset them to the chosen preset. |
| **Reduced motion** | Stop automatic camera tilt and jolts in Action and towns while keeping manual rotation, zoom, and recentering. |
| **Screen ratio** | Choose 4:3, 16:9, 16:10, or Stretch. |
| **Automatic screen ratio** | Fit the game view to the window as you resize it. Action stages cap at 16:9 in Auto. |
| **Pixel aspect** | Choose the original CRT pixel proportions or square pixels. |
| **Window mode** | Play in a window, borderless fullscreen, or exclusive fullscreen. |
| **Render resolution** | Use **Native** or a preset from 480p to 2160p for flat and 3D views. |
| **3D anti-aliasing** | Smooth jagged edges with the lighter FXAA filter or use SMAA to preserve more corner detail. |
| **3D supersampling** | Draw 3D scenes at a higher resolution and shrink them to fit for smoother edges. This takes more GPU time. |
| **Refresh rate** | Choose Vsync, Uncapped, a custom FPS limit, or Unlimited. |
| **Graphics API** | Choose a graphics API and relaunch the app to apply it. The game falls back to Automatic if the selected API can't start. |
| **FPS counter** | Check how many frames the game displays each second. |
| **Performance overlay** | Inspect frame timing while you play. [Performance overlay guide](docs/performance-overlay.md) |
| **Widescreen HUD size** | Resize the separate widescreen HUD from 25% to 400%. |
| **Settings menu size** | Fit the menu automatically or resize it independently, up to 800%. |
| **Live authentic comparison** | Switch between the original SNES presentation and the enhanced view, or show the original picture as an inset. |
| **Picture-in-picture corner** | Move the inset to any corner. |
| **Separate comparison window** | Open the original view in a resizable desktop window. |
| **Comparison fullscreen** | Put the separate view fullscreen on another monitor while keeping the main game in its own window mode. |

See [Display and scaling](docs/manual.md#display-and-scaling),
[graphics settings](#gpu-and-crt-effects), and
[Live authentic comparison](#live-authentic-comparison).

</details>

#### Audio

<details>
<summary>Volume, dialogue sounds, and replacement music</summary>

| Feature | What you can do |
|---|---|
| **Independent volume controls** | Set master, music, and sound-effect volume separately, or mute all output. |
| **Dialogue text blip** | Mute the sound that plays as Sky Palace dialogue appears. |
| **Extended sound channels** | Keep all eight music voices and add 32 voices for sound effects. |
| **Audio frequency** | Match the device rate automatically or choose a fixed rate. SDL uses at least 44.1 kHz for output. |
| **Audio buffer size** | Adjust the audio buffer and restart to apply it. |
| **Enhanced music** | Switch between original and replacement music while a song is playing. |
| **Instrument packs** | Change the sounds used to play the original soundtrack. Install an instrument `.o2r` in Manage Mods and turn on Enhanced music. [Instrument pack guide](docs/instrument-packs.md) |
| **Replacement music fades** | Hear replacement tracks fade at the original game's pace during transitions, including boss entrances. |

See the [audio settings](docs/manual.md#audio) and
[music and artwork replacements](#asset-and-music-replacements).

</details>

#### Builder and mods

<details>
<summary>Mod packs, previews, controller navigation, and build reports</summary>

| Feature | What you can do |
|---|---|
| **Mod catalog** | Install and manage music, instrument, title artwork, language, and manual packs in Manage Mods. Filter the list by type and preview supported content. |
| **Guided setup** | Choose your USA ROM, build, and launch from Play. Visit Workshop while the build runs. |
| **Rebuild reminders** | Compare an installed game with the Builder's bundled release and choose when to update. |
| **Saved ROM for rebuilding** | Rebuild without finding the original ROM again. The Builder keeps a local copy in your game folder. |
| **Multiple pack imports** | Drop several packs on the Builder and see the installation result for each file. |
| **Replacement choices** | Choose which pack to use when several replace the same track, region, or other content. Disabling and re-enabling a selected pack restores its preference. |
| **Music previews** | Browse the original soundtrack and active replacements. Play, pause, or seek ten seconds at a time. Desktop previews also have a volume control. |
| **Language previews and search** | Check sample text, coverage, and US fallback entries. Find installed packs by name, locale, ID, or filename. |
| **Pack creation and export** | Create music, title artwork, language, and manual packs in Workshop. Install them in your game or export `.o2r` archives. |
| **Legacy customization import** | Review existing music, title artwork, and manual replacements and convert compatible entries to packs with backups. Legacy `.arlang` releases convert when installed. |
| **Big Screen** | Use a controller to set up, build, manage mods, and launch. Switch between desktop and Big Screen with F8 or Menu / Options. |
| **Controller file browser** | Choose ROMs and mods without a mouse. Each picker remembers its last folder. |
| **Builder scenery** | Choose a locally extracted game scene or open sky, and control its motion. Desktop and Big Screen share these choices for the browser session. |
| **RecompLauncher support** | Build, update, and launch through RecompLauncher using your own ROM. The Builder also discovers packs in the launcher's mod folder. |
| **Workshop draft protection** | Keep drafts while moving between sections and check for unsaved changes before leaving or quitting. Save editable projects separately from exported packs. |
| **Build logs and reports** | Review the last build log from Setup or save a report after a failed build. |
| **Close Builder after launch** | Let the standalone Builder close when the game starts. Unsaved Workshop work and pending mod writes keep it open. |

See the [Builder and Workshop guide](docs/builder-workshop.md) and
[Big Screen controls](docs/desktop-packaging.md#builder-big-screen).

</details>

#### Randomizer

<details>
<summary>Seeded campaigns, enemy shuffles, and item rolls</summary>

The experimental campaign randomizer appears at the title screen with **Show
debug settings** enabled. Full randomized campaigns still need playtesting.
[Seeded campaigns](docs/actraiser-1/randomizer.md)

| Feature | What you can do |
|---|---|
| **Seeded campaigns** | Use the same seed and settings to reproduce a campaign's rolls. Your save remembers the recipe. |
| **Regional rule rolls** | Roll US, Japanese, or European rules separately for action stages and towns. |
| **Enemy shuffle** | Shuffle enemy types on a map or across an act. |
| **Enemy health** | Scale enemy health for a seeded campaign. |
| **Enemy damage** | Scale damage from enemy contact and attacks. |
| **Statue drops** | Shuffle existing rewards or roll new ones for breakable statues. |
| **Statue placement** | Shuffle breakable statues among their existing positions on a map. |
| **Monster lair positions** | Shuffle the lairs among their existing locations in each town. |
| **Monster lair types** | Change which monster each lair spawns. |

</details>

#### Cheats and practice tools

<details>
<summary>Invulnerability, spell controls, and level warp</summary>

| Feature | What you can do |
|---|---|
| **Infinite action health** | Restore full HP even if you enable it after taking damage. Refills pause during stage clear and resume in the next action stage. |
| **Infinite magic scrolls** | Cast from a temporary supply. With the European spell stack, casting leaves the top spell in place. |
| **Infinite miracle points** | Keep SP full in towns. |
| **Infinite angel health** | Keep the angel's health full in towns. |
| **No knockback** | **On** keeps damage and brief protection after hits while removing recoil and stun. **Retro** keeps the original constant invulnerability and flashing. |
| **Freeze timer** | Freeze the timer during play. After a boss defeat, the remaining time still counts toward your score. |
| **Moonjump** | Hold jump to fly while you control the Master. Scripted sequences pause flight. |
| **Ranged sword** | Fire sword beams and double melee damage. Turning it off keeps any sword power-up you collected. |
| **All magic** | Unlock all four spells permanently and keep your equipped spell. |
| **Cycle magic spell** | Use a rebindable control to cycle through unlocked spells during a stage. |
| **Custom Pro Action Replay codes** | Apply your own supported codes. |
| **Level warp** | Jump to a known room for testing from the debug tools. |

See [Cheats](docs/manual.md#cheats) and [Level warp](docs/manual.md#level-warp).

</details>

### Action scene and effects editor

Use the offline [action editor](tools/action_editor/README.md) to paint tiles,
extend a room for widescreen, or change how its layers and effects look.
In the Voxel preview, click a tile or a whole object. Try changes to its
shape or artwork before applying them together. **Save project** keeps
your scenery and effects in one archive. Copy tile selections between rooms
that share the same background graphics, palettes, and animations. The guide
explains how to load the edited room in your game.

Source builds also produce a [mobile level viewer](tools/action_editor/README.md#mobile-level-audits)
with touch pan, orbit, and zoom. Compare against the original 2D view, pin a
visual issue, and save an annotated screenshot and report.

### Mod packs

Open **Manage Mods** in the Builder or drop an `.o2r` pack onto it. Supported
packs contain music, instruments, title artwork, languages, or manuals.
Preview supported content before enabling it, and choose which replacement
to use when packs overlap.
Desktop and Big Screen share the same catalog and selections.

Use **Workshop** to create a pack, then choose **Install in game** to use it
locally or **Export .o2r…** to save an archive. For translations, keep an editable
project for future changes as well as the exported pack. Existing
customizations can move into packs through the
[legacy customization review](docs/builder-workshop.md#move-legacy-customizations-to-manage-mods).
These asset packs are the foundation for broader mod support.

Instrument packs use a file-based authoring workflow. See
[making an instrument pack](docs/instrument-packs.md) to create one from your own samples.

### Asset and music replacements

Choose the included English or Japanese HD title in **Manage Mods → Title
artwork**, or create your own title pack in Workshop. New installations use
the original ROM title until you enable a replacement. The title art can
follow the original Mode 7 rotation and zoom at higher resolution.

In **Workshop → Music**, preview the original tracks from your ROM, choose
your own Ogg Vorbis files, and set loop points if needed. **Split by level**
lets Bloodpool and Kasandora use different files even when they share an
original song. Export your selections as a music pack or install them in your
game. The original sound effects still play.
[Workshop guide](docs/builder-workshop.md) · [Music loop settings](docs/manual.md#music-musicname-entries-files-under-game-assetsaudio)

### Languages and enhanced text

Install and enable a translation in **Manage Mods → Languages**, then restart
the game and select it under **Language → Text source**. In **Workshop →
Languages**, create or edit your own translation and export it as an `.o2r`
pack for others to install. Legacy `.arlang` releases convert on installation.
You can adjust font size and use fallback fonts for characters your main font
lacks. The original US text remains available with its original font.
See the [language pack guide](docs/language-packs.md).

![Editing an example French translation beside the original US dialogue in Workshop](/assets/language-workshop.webp)

### Regional rules, artwork, and music

Build with the USA ROM, then open **Settings → Regions**. Choose US,
Japanese, or European rules, or mix them. For example, you can use US stages
with Japanese boss behavior. Your campaign remembers its choices. The USA ROM
is enough to use the gameplay rules. To add regional art and music from your
own regional ROMs, select them in **Setup → ROM checklist** and choose
**Import selected extras**, or include them with your first build. To use an
existing `.armedia` file, open **Import a private regional media archive** in
Setup. Your text language is a separate choice.
See [regional rules](docs/actraiser-1/regional-settings.md) and
[regional artwork and music](docs/actraiser-1/regional-media.md).

## Development

### Build from source

For iPhone, follow the [iPhone build guide](docs/ios.md). It covers Xcode,
Simulator and signing your own build. The steps below build the desktop game.

Install Go 1.27.4 or newer, CMake 3.25 or newer, GNU Make, a C/C++ compiler,
and the development libraries for SDL3 3.4+ and SDL3_ttf 3.2+. On macOS you
can use the Xcode Command Line Tools. On Windows, use a native compiler and
a shell with Make.

Clone the repository and initialize [snesrecomp-go](https://github.com/DerrickGold/snesrecomp-go),
which supplies the pinned recompiler and portable runner:

```sh
git clone https://github.com/DerrickGold/ar-recomp.git
cd ar-recomp
git submodule update --init --recursive snesrecomp-go
```

After a pull or branch switch, run
`git submodule update --init --recursive snesrecomp-go` from the repository root.
This checks out the exact revisions the project expects.
The experimental DS target also uses
[snesrecomp-nds](https://github.com/DerrickGold/snesrecomp-nds); initialize
`platforms/nds/snesds` if you are working on that target. Normal desktop,
Android, and release builds do not need it.
GitHub's source ZIP omits the submodule files. If an older checkout
has files left in `snesrecomp-go/` or `platforms/nds/snesds/`, see the
[upgrade instructions](CONTRIBUTING.md#recompiler-and-runner).

```sh
make dev ROM=/absolute/path/to/your-usa-rom.sfc
./build-release/ActRaiserRecomp /absolute/path/to/your-usa-rom.sfc --config config.ini
```

`make dev` generates the game code if needed, builds the optimized
`play` preset, and creates `config.ini` if it doesn't exist. You can omit
`ROM=…` if your ROM is named `ar.sfc` at the repository root. To rebuild
after editing C or C++, run `cmake --build --preset play`. If a toolchain
update changes code generation, [regenerate the existing banks](CONTRIBUTING.md#recompiler-and-runner)
before rebuilding.

See [Android setup and source builds](docs/android.md) for the debug APK and
[desktop packaging](docs/desktop-packaging.md) to package a game or Builder.
To split release builds across machines, use
`make release-remote build-host other-host localhost` with your own SSH
aliases. See [remote builds](docs/desktop-packaging.md#packaging-across-build-hosts).

### Layout and testing

The recompiler translates the USA ROM's 65816 machine code into C on your
machine. That code lives in `src/gen/` and stays out of the repository.
`src/` contains the runtime and game enhancements. `installer/` contains the
Builder, Workshop, and packaging. The `snesrecomp-go/` submodule supplies
the shared recompiler, build tools and portable runner. See
[updating the pin](CONTRIBUTING.md#recompiler-and-runner) for the workflow. `snesbuild.ini` lists the runtime sources for local and
packaged builds.

| Preset | When to use it |
|---|---|
| `play` | Build an optimized game in `build-release/` to play locally. |
| `dev` | Run tests or record diagnostics from a Debug build. |
| `trace` | Include generated CPU instrumentation when you need a detailed trace. |
| `asan` | Check memory errors and undefined behavior. |
| `control` | Compare performance with an optimized build that uses flat town terrain. |

See [Contributing](CONTRIBUTING.md) for setup. Run `make check-quality` to
check the source or `make check` to run the full set of ROM-free checks.
Recorded gameplay replays let developers compare game state and performance.
See the [benchmark definitions](tools/runner-bench.json) for details.

[How emulation, recompilation, and decompilation differ](https://derrickgold.github.io/emu-recomp-decomp/)

### Retail US core for host ports

Use the local USA ROM and the existing bank configuration to generate a
compact core in a separate output directory.

```sh
go -C snesrecomp-go run ./cmd/v2regen regen \
  --rom ../ar.sfc --cfg-dir ../recomp --out-dir ../build-stock-gen \
  --funcs-out ../build-stock-gen/funcs.h --compact-code --rdnmi-read-sites --allow-stubs
cmake -S . -B build-stock-core -DAR_BUILD_STOCK_US_CORE=ON \
  -DCMAKE_BUILD_TYPE=MinSizeRel -DACTRAISER_GEN_DIR="$PWD/build-stock-gen" \
  -DACTRAISER_FUNCS_DIR="$PWD/build-stock-gen"
cmake --build build-stock-core
```

The `actraiser_stock_us` archive uses the game code and HLEs on this branch,
retail text and name entry, and stock settings. It omits the diorama background
packet, live terrain cache, and the randomizer’s 1 MiB ROM copy. The build
uses C and the runner SDK headers and
requires no SDL, font, or DS dependencies.

A CMake port can include `cmake/StockUsCore.cmake` and call
`actraiser_add_stock_us_core(target)`. Other build systems can use the
same [source list](cmake/StockUsCoreSources.txt), define `AR_STOCK_US=1`,
and supply the matching generated C and `funcs.h`. The port links its
configured runner and provides host services, including presentation,
audio, and storage. The core still uses the existing game coroutine
implementation. A bare-metal port supplies its coroutine backend and
chooses its own ROM and generated-code residency.

### Experimental Nintendo DS

Configure `AR_BUILD_EXPERIMENTAL_NDS=ON` and build `nds-stock-us` to produce
a 4 MiB stock US cartridge that loads the input ROM from DLDI storage.
The DS platform is pinned at `platforms/nds/snesds/`. This target stays outside
the desktop releases. See the [NDS build and replay guide](platforms/nds/README.md).

## Documentation

- **Play or update:** [Player manual](docs/manual.md),
  [release notes](https://github.com/DerrickGold/ar-recomp/releases), and
  [desktop packaging](docs/desktop-packaging.md).
- **Make something:** [Workshop](docs/builder-workshop.md),
  [action editor](tools/action_editor/README.md), and [language packs](docs/language-packs.md).
- **Find a reference:** [Documentation index](docs/README.md),
  [ActRaiser 1 research](docs/actraiser-1/README.md),
  [Builder development](installer/README.md), and [recompiler development](https://github.com/DerrickGold/snesrecomp-go#readme).

## License

The repository's original source, including the runtime, tooling,
`recomp/*.cfg`, and documentation, is [MIT-licensed](LICENSE). This license does
not cover the ActRaiser ROM or material derived from it; the Scope section of
the license defines the boundary.

The Go implementation, tooling, tests, documentation, and project-authored
portable C runner under `snesrecomp-go/` use a separate
[MIT license](https://github.com/DerrickGold/snesrecomp-go/blob/main/LICENSE). Its slot-accurate S-DSP contains
adaptations from the MIT-licensed Snaggletooth project. The exact scope,
historical lineage, and retained third-party notices are documented in
[`snesrecomp-go/LICENSE_SCOPE.md`](https://github.com/DerrickGold/snesrecomp-go/blob/main/LICENSE_SCOPE.md),
[`snesrecomp-go/ATTRIBUTION.md`](https://github.com/DerrickGold/snesrecomp-go/blob/main/ATTRIBUTION.md), and
[`snesrecomp-go/THIRD_PARTY_NOTICES.md`](https://github.com/DerrickGold/snesrecomp-go/blob/main/THIRD_PARTY_NOTICES.md).
The DS platform has its own [MIT license](https://github.com/DerrickGold/snesrecomp-nds/blob/main/LICENSE)
and [third-party notices](https://github.com/DerrickGold/snesrecomp-nds/blob/main/THIRD_PARTY_NOTICES.md).
ActRaiser Builder resources and game-distribution dependencies are documented
separately in
[`installer/THIRD_PARTY_NOTICES.md`](installer/THIRD_PARTY_NOTICES.md).
