# Android setup and source builds

Android support is **experimental** and needs more testing across devices.
The released Builder APK builds and runs the game on your device from your own
ActRaiser (USA) ROM. It requires **Android 10 or newer**, an **arm64 device**,
and **Vulkan**. If you run into a problem,
[open a GitHub issue](https://github.com/DerrickGold/ar-recomp/issues) with your
device model, Android version, and what happened.

## Installing a released Android Builder

Each release includes `ActRaiserRecompBuilder-<version>-android-arm64.apk`
with a `.sha256` checksum beside it. The app is not on Google Play, so you
install it yourself ("sideloading"):

1. Download the APK on the phone, or on a computer and copy it over.
2. Optional, recommended: check that it is the real release. On a computer,
   compare `shasum -a 256 ActRaiserRecompBuilder-*.apk` with the `.sha256`
   file, and check who signed it with
   `apksigner verify --print-certs ActRaiserRecompBuilder-*.apk` (from the
   Android SDK's build-tools). The certificate's SHA-256 digest must be the
   one in this repository's
   [`tools/android/release-certificate.sha256`](../tools/android/release-certificate.sha256).
   On the phone, the AppVerifier app shows the same digest.
3. Open the APK. Android asks once whether the app you opened it from (your
   browser or file manager) may install apps; allow it.
4. To update, install a newer release the same way. Android only accepts an
   update signed with the same key, so your ROM, builds, saves and settings
   carry over. Uninstalling deletes them.

If installation fails, include the exact Android warning and your device model
when [reporting the problem](https://github.com/DerrickGold/ar-recomp/issues).

## Build and play on the device

1. On first launch, let the app unpack its build tools.
2. On **Play**, tap **Choose US ROM…** and select your ActRaiser (USA) ROM.
3. Tap **Build game**. Allow several minutes and keep the app on screen for
   the best build speed. The notification shows progress if you switch away.
4. Tap **Play ActRaiser**. Saves and settings stay in the app's private storage.

To update, install the newer APK and rebuild from your saved ROM when prompted.
You do not need to uninstall the app; uninstalling deletes its private data.

## Building APKs from source

You can also build either the game APK or the Builder APK on a computer.
The game APK made by `make android` contains your ROM and is for your own use.
The Builder APK contains build tools and no ROM.

### What you need

- A Git checkout on **macOS or Linux**. Before building either APK from
  source, run `git submodule update --init --recursive snesrecomp-go` at the repository
  root to load the pinned recompiler and runtime.
- Your **US ROM** for `make android`. You can build the Android Builder
  without a ROM.
- **Go 1.27.4** or newer, **GNU Make** and **CMake** (Ninja is used when
  installed). The build fetches its own pinned Zig compiler.
- **JDK 17**, and the **Android SDK** with these packages: `platform-tools`,
  `platforms;android-35`, `build-tools;35.0.0` and `ndk;28.2.13676358`.
  Installing them asks you to accept Google's Android SDK license.
- An **arm64 Android device** running **Android 10 or newer** with **Vulkan**
  support (most phones from the last several years). Devices that use 16 KB
  memory pages (an Android 15+ option) are supported: every library in the
  APKs is 16 KB-aligned, and the build refuses one that is not.

On macOS:

```sh
brew install go cmake openjdk@17
brew install --cask android-commandlinetools
```

```sh
export ANDROID_HOME="$HOME/Library/Android/sdk"
sdkmanager --sdk_root="$ANDROID_HOME" --licenses
sdkmanager --sdk_root="$ANDROID_HOME" "platform-tools" "platforms;android-35" "build-tools;35.0.0" "ndk;28.2.13676358"
```

On Linux, install a JDK 17 package and Google's command-line tools, set
`JAVA_HOME`, and set `ANDROID_HOME` to your SDK folder. The build finds the
SDK at `$ANDROID_HOME`, or at `~/Library/Android/sdk` when that is unset.
Gradle needs a JDK 17–23: the build keeps `JAVA_HOME` only when it is one, and
otherwise uses an installed one and prints which (for example when a shell
profile still sets `JAVA_HOME` to an old JDK 8).

### Build the game APK

<a name="build-the-apk"></a>

From the repository root:

```sh
make android ROM=/absolute/path/to/your-usa-rom.sfc
```

If the path contains spaces or brackets, as in the No-Intro name
`ActRaiser (USA).sfc`, put quotes around it:
`make android ROM="$HOME/roms/ActRaiser (USA).sfc"`.

This prepares the native US language source, generates the game code if
`src/gen/` is empty, cross-compiles the game for Android, and packages
`build/android/ActRaiserRecomp-debug.apk`. The first build downloads the pinned
Zig compiler, SDL's official Android release and the Gradle build tool, all
checksum-verified, plus the SDL3_ttf source (about 40 MB with its font
libraries), which it compiles once in about half a minute because SDL's
prebuilt Android SDL3_ttf 3.2.2 is not 16 KB page-aligned. Depending on your
connection that can take 5–20 minutes,
plus a few minutes of compiling. Later builds recompile only what changed.

For testing only, a build can also install on **Android 9** (API 28), for
example an older tablet. Released builds stay at Android 10:

```sh
AR_ANDROID_TARGET=aarch64-linux-android.28 AR_GRADLE_ARGS=-ParMinSdk=28 \
  make android ROM=/absolute/path/to/your-usa-rom.sfc
```

It has been tried on a 2020 Fire HD 8 (Android 9) and the Android 15 emulator.

To test compact code generation with the US ROM at `ar.sfc`, regenerate
before packaging so `make android` picks up the compact sources.

```sh
tools/regen.sh --compact-code --allow-stubs
AR_ANDROID_TARGET=aarch64-linux-android.28 AR_GRADLE_ARGS=-ParMinSdk=28 \
  make android ROM=ar.sfc
```

Use `tools/regen.sh --allow-stubs` to regenerate the baseline for a comparison.
Both modes currently report unresolved traps for the broad US configuration.
The `--allow-stubs` flag keeps those runtime guards and allows the preview build.

### Build the Builder APK

<a name="build-on-the-phone-the-android-builder-experimental"></a>

The Android Builder is an app that runs the Builder and Workshop on the phone
itself and builds the game there from your ROM, so the APK holds no ROM and
nothing needs to be built on a computer after installing it:

```sh
make android-builder INSTALL=1
```

This packages `build/android-builder/ActRaiserBuilder-debug.apk` (about 185 MB:
the Builder, the pinned Zig compiler and the game's build inputs) and, with
`INSTALL=1`, installs and opens it. It needs the JDK and Android SDK packages
listed above, but no ROM. This development build is called **ActRaiser Builder
(dev)** on the phone and installs beside a released copy instead of replacing
it; the two keep separate data.

Use the [on-device setup steps](#build-and-play-on-the-device) after installation.

The Workshop uses a touch layout on phones: a tab bar along the bottom in
portrait and a side rail in landscape. Mods, music and languages work as on
the desktop, including imported ActRaiser 2 content (the Builder compiles it
too, which adds to the build time), except that the Languages font check and
dialogue playback are not available on Android yet.

## RecompLauncher cloud saves

The Android Builder integrates [RecompLauncher's SaveDoor provider](https://github.com/elripalda/RecompLauncher/blob/main/docs/android/RecompSaveDoor.java)
to let the signed RecompLauncher app back up and restore `game/saves` in the
Builder's private files. The provider checks the launcher's package name and
signing certificate before granting access.

Android and desktop builds use interchangeable saves, exercised by testing
Android builds with seeded PC saves. The shared `recomplauncher.json` shipped
with desktop releases declares `android_saves_shared: true`, so RecompLauncher
can use the same cloud saves on both. Its single desktop save-folder entry
corresponds to the provider's `{files}/game/saves` entry.

## Releasing the Android Builder

For maintainers. The release APK is part of the default `make release` and
`make release-remote` matrix. Build the full release or just the APK:

```sh
make release
make release-remote build-host
make release-android-arm64
```

It writes `release/ActRaiserRecompBuilder-<version>-android-arm64.apk` and its
`.sha256`, named like the desktop downloads. The machine that builds it needs
the JDK and Android SDK packages listed in [What you need](#what-you-need),
`zip`, and the release key below. Linux hosts default to `~/Android/Sdk`; set
`ANDROID_HOME` otherwise. `make release-remote` always builds the APK on the
machine you run it from, never on a remote host, so the key and the Android
SDK are needed only there.

What the release build does differently from `make android-builder`:

- **A release build**, not debuggable, without WebView debugging, under the
  final package name `io.github.derrickgold.arrecomp.builder`.
- **Version.** `versionName` is the release version. `versionCode`, which
  Android uses to tell an update from a downgrade, counts the minutes from
  2020-01-01 UTC to the release commit, so every later commit releases with a
  larger one. `release-remote` sends the coordinator's commit time to its
  Git-free workers (`RELEASE_COMMIT_TIME` overrides it).
- **Signing.** The APK is aligned and signed with APK Signature Schemes v2 and
  v3 by `tools/android/sign-release-apk.sh`, which then verifies the
  signature, refuses any certificate other than the pinned one, and checks the
  package name, version and that it is not debuggable.
- **Contents.** `utils/` holds exactly what the desktop packages install
  (`installer/packaging/utils-content.cmake`), plus the notices for what only
  the APK carries: SDL3, SDL3_ttf and its libraries, Zig, Go and the NDK
  sysroot, under `utils/licenses/`.

### The release key

Every copy of the app trusts one signing key for life: updates signed with
anything else do not install. Create it once, on the machine that will sign
releases:

```sh
tools/android/create-release-key.sh
```

It asks for a password and writes `~/.config/actraiser-recomp/android/release.p12`
and `~/.config/actraiser-recomp/android-signing.env` (readable only by you),
which the release build reads, including over `release-remote`'s
non-interactive SSH. You can set the same variables in the environment instead:
`ACTRAISER_ANDROID_KEYSTORE`, `ACTRAISER_ANDROID_KEY_ALIAS`,
`ACTRAISER_ANDROID_KEYSTORE_PASS` and, only if it differs,
`ACTRAISER_ANDROID_KEY_PASS`. Then:

1. Commit the printed certificate digest as
   `tools/android/release-certificate.sha256`. Releases fail until it exists,
   and whenever the key does not match it.
2. Back up the keystore and its password offline. A lost key cannot be
   replaced: players would have to uninstall, losing their data, to move to a
   new one. A compromised key can be rotated to a new one with
   `apksigner rotate`, thanks to the v3 signature.
3. Keep the key on the coordinating machine. With `release-remote`,
   `android-arm64` always builds locally; remote workers only build desktop
   targets and do not receive the key.
4. For Android's developer verification, register the package name
   `io.github.derrickgold.arrecomp.builder` and this key in the Android
   Developer Console before it applies to your players' regions.

## Install on your device

1. On the device, turn on **Developer options**, then **USB debugging**.
2. Connect it over USB and accept the debugging prompt on its screen.
3. Install and launch:

   ```sh
   make android ROM=/absolute/path/to/your-usa-rom.sfc INSTALL=1
   ```

   If more than one device or emulator is connected, choose one first, for
   example `export ANDROID_SERIAL=<serial from adb devices>`.

USB installation is the recommended route. Copying the APK to the device and
opening it there also works, but newer Android releases restrict apps from
developers Google has not verified. Every preview APK is signed with your own
machine's debug key, so it counts as one of those apps.

Updating from the same computer keeps your data. Installing a build signed on
a different computer requires uninstalling first, which **deletes your saves**
(see below).

## Playing

- **Touch controls** appear over the game: a D-pad on the left, the SNES
  **A/B/X/Y** buttons on the right, **L/R** at the top corners, and
  **Select/Start** at the bottom with **MENU** just above them. **MENU** opens
  the settings overlay. The
  pad appears as **Touch controls** under Controls → Devices. Rebind its
  buttons under **Controls → Gamepad**: select an action, then tap the touch
  button you want to use. Touch and physical controllers share these saved
  bindings; use **Auto** or **Gamepad** as the input device. **MENU** always
  opens settings or cancels an active rebind, and the phone's **Back** button
  or gesture does the same, stepping back out of the menu. Each press of a
  touch button gives a short tap of vibration; turn it off with the phone's
  own touch feedback setting.
- **The settings menu** uses the Touch layout by default in either orientation.
  Use **Video → General → Settings menu layout** to switch to **Classic**.
  The change applies immediately. Use a controller, keyboard, or the on-screen
  gamepad to navigate Classic and switch back from the same row.
  In Touch, tap a section, then tap a setting: switches flip on
  a tap, and other settings open a list or a slider at the bottom of the
  screen. Long-press a setting to get **Default**. Drag to scroll. A
  connected controller or keyboard can drive it too. **Back**
  closes a list first, then the page, then the menu. The Touch layout hides
  the on-screen gamepad. When rebinding a gamepad button with no
  controller connected: the controls come back so you can tap the button to
  use.
- **Saves** lists your ten slots as cards. Tap one to see its summary and
  regions, with a button to switch to it or start a new game there. A new
  game's setup opens as its own page: the starting regions and, when debug
  settings are on, the randomizer options and a number pad for the seed.
  **Advanced** holds the save settings for the slot you're playing.
- **The manual** opens full screen: two-page spreads in landscape (when the
  Two-page spreads setting is on), one page at a time in portrait. Tap the left or
  right side, or swipe, to turn the page. Pinch, or use **+** and **−**, to
  zoom, and drag a zoomed page to move around it. **Back** or **✕** closes it.
- **Gamepads** work as on desktop. The touch controls hide while one is
  connected. Over the game they also fade out after eight seconds without a
  touch, or as soon as you press a key or a controller button; the next touch
  brings them back and still counts as a press.
- The game follows the phone's rotation and the system rotation lock. In
  landscape it runs full screen with the controls over it. Held upright, the
  game takes the top half of the screen and the controls the bottom half.
- **Leaving the game:** switching apps or locking the phone pauses it, and it
  resumes where you left it. **Exit to desktop** saves and closes the game, and
  removes it from the recent-apps list.

### Controller navigation without touch

<a name="android-tv"></a>

The Builder and the in-game Touch settings layout accept controller input,
so their menus can be used without a touchscreen. Android TV and other
device types still need testing.

In **Big Screen**, use the D-pad or left stick to move, the bottom face
button to confirm, and the right face button to go back. A remote's Select
and Back buttons serve the same menu actions. The Builder's **Mobile view**
uses the same installation. Open **Builder Settings → Big Screen** or press
the controller's Menu button to switch back.

Big Screen can browse the Builder's **Imports folder** or open the Android
file picker. If the device has no file picker, copy your ROM or mod files to the
Builder's app-specific `Android/data/io.github.derrickgold.arrecomp.builder/files/Imports/`
folder and select them with the in-app browser.

Use a gamepad for gameplay. Its left-stick click or Guide button opens the
settings overlay, as does Android's Back action. The same Touch layout
accepts touch, keyboard, and controller input.
Use the controller's D-pad and shoulders to navigate settings and switch tabs.

## Your data

The released **Builder APK** keeps its game, ROM, saves, settings, and mods in
its private `files/game/` directory. This directory is separate from the
external **Imports** folder and is not normally accessible over USB. Use
the game's save import/export controls to transfer campaigns, or
[RecompLauncher cloud saves](#recomplauncher-cloud-saves) for backup and restore.

The separate **game APK built from source** normally stores data at:

```text
Android/data/io.github.derrickgold.arrecomp/files/game/
```

Where the device permits USB access, you can copy files into this folder.
To replace music or artwork manually, use `game-assets/` and the file names that
`game-assets/manifest.ini` lists. They take effect the next time the game
starts, with no rebuild. Installing a newer APK refreshes the files the APK
ships, including `manifest.ini`, but leaves files you added alone. Your
`config.ini` and `settings.ini` are never overwritten.

**Uninstalling either app deletes its data.** Export or back up your saves
before uninstalling.

## Known limitations

- The game prepares its shaders at launch, behind the angel loading screen. On
  some phones this takes several seconds. With **Action 3D** set to **Voxel 3D
  (WIP)**, the same loading screen returns once per session while that mode
  prepares.
- Android may close the game while it is in the background. Save in-game before
  switching away for long.
- Only arm64 devices are supported. x86_64 emulators and Chromebooks are not.

## Reporting problems

Include the device model and Android version. The game's console output goes
to the system log:

```sh
adb logcat -s ActRaiser SDL
```

Each launch also writes a log under `runs/` in the data folder above. For a
crash, `adb logcat -b crash` shows the native backtrace.
