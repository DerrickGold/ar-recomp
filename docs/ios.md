# Build ActRaiser Recomp for iPhone

Build a standalone game on your Mac from your own **ActRaiser (USA) revision 0**
ROM. The game runs directly on the phone. There is no iPhone Builder download.

**Experimental.** The game reached the title screen and opening name prompt
in Simulator. Signing and play on a physical iPhone still need testing.
The device build targets arm64 iPhones running iOS 16 or later.

| Goal | Command after setup |
|---|---|
| [Run on your iPhone](#run-on-your-iphone) | `make ios-xcode IOS_BUNDLE_ID=com.yourname.actraiser` |
| [Try it without a phone](#run-in-simulator) | `make ios-sim INSTALL=1` |
| [Create an unsigned IPA](#create-an-unsigned-ipa) | `make ios` |

**Keep your build private.** The app, IPA and generated source contain
cartridge data or code derived from it. Keep them out of Git, release
uploads and issue attachments.

## Set up your Mac

1. Install the full Xcode app. Open it once and finish installing iOS support.
   For Simulator, use an Apple Silicon Mac and install an
   [iOS Simulator runtime](https://developer.apple.com/documentation/xcode/downloading-and-installing-additional-xcode-components).
2. Install Git, Make, CMake 3.25+, Ninja, Python 3.9+ and Go 1.27.4+.
   Xcode provides Git and Make. If you use Homebrew, install the other
   tools with `brew install cmake ninja python go`.
3. In Terminal, check that Xcode can find the iPhone SDK and that your
   tools are on the search path.

```sh
xcodebuild -version
xcrun --sdk iphoneos --show-sdk-version
cmake --version
ninja --version
python3 --version
go version
```

If the first two commands report that only Command Line Tools are active,
select your Xcode installation under **Xcode → Settings → Locations →
Command Line Tools**.

## Get the source and your ROM

Clone with Git so you can fetch the pinned recompiler. GitHub's source ZIP
omits that submodule. Run these commands in Terminal.

```sh
git clone https://github.com/DerrickGold/ar-recomp.git
cd ar-recomp
git submodule update --init --recursive snesrecomp-go
```

For an existing checkout, run just the last command from the project root.
Run all remaining commands from that same directory.

Place your cartridge dump in the project root as `ar.sfc`, or keep it elsewhere
and add `ROM="/absolute/path/to/ActRaiser (USA).sfc"` to any `make` command.
The build accepts an optional 512-byte copier header and verifies the
[USA cartridge checksum](builder-workshop.md#supported-rom-checksums).

The first build generates game code with Go and compiles SDL 3.4.12 from
source. It downloads and verifies the SDL archive if it isn't cached locally.
Allow several minutes for the first build. You can skip the desktop build
and system SDL installation.

## Run on your iPhone

1. In **Xcode → Settings → Apple Accounts**, sign in with your Apple Account.
2. Choose a unique bundle ID. Replace `yourname` below with your own identifier.
   Keep the ID and team stable across builds so updates use the same app data.

   ```sh
   make ios-xcode IOS_BUNDLE_ID=com.yourname.actraiser
   open build/ios/xcode/ActRaiserRecomp.xcodeproj
   ```

3. Connect and unlock the phone. Trust the Mac if prompted. After pairing,
   enable **Settings → Privacy & Security → Developer Mode** on the phone
   and follow the restart and confirmation prompts. See Apple's
   [Developer Mode guide](https://developer.apple.com/documentation/xcode/enabling-developer-mode-on-a-device).
4. Select the **ActRaiserRecomp** app target in Xcode. Under **Signing &
   Capabilities**, select your team and enable **Automatically manage signing**.
5. Select the **ActRaiserRecomp** scheme and your connected iPhone as the
   run destination. Choose **Product → Run**. Xcode builds, signs and
   installs your copy. See Apple's [device setup and signing guide](https://developer.apple.com/documentation/xcode/running-your-app-on-simulated-or-physical-devices)
   if Xcode cannot pair or provision the phone.

This project links SDL built for a physical phone. Use the separate
Simulator command below for a simulated device. Regenerating the project
can overwrite edits made in Xcode, including the team selection.

## Run in Simulator

Open Simulator on your Apple Silicon Mac and start an iPhone. Wait for its
Home Screen, then run the build and install command.

```sh
open -a Simulator
xcrun simctl list devices booted
make ios-sim INSTALL=1
```

If several devices are booted, copy the iPhone's UDID from the list and use
`make ios-sim INSTALL=1 IOS_SIMULATOR="your-device-UDID"`. To build only,
run `make ios-sim`. The app is at
`build/ios/iphonesimulator/ActRaiserRecomp.app`.

On first launch, allow Metal time to compile the shaders. **Save Manager**
opens before gameplay when there are no campaigns. The launch command disables
MFi detection because Simulator can report a virtual controller that hides
the touch buttons. To test with a controller, run
`SIMCTL_CHILD_SDL_JOYSTICK_MFI=1 make ios-sim INSTALL=1`. The phone build
retains normal controller detection.

## Create an unsigned IPA

Use this option only if you already have a separate signing workflow.
For a connected phone, the [Xcode steps](#run-on-your-iphone) handle signing
and installation together.

```sh
make ios
```

The output is `build/ios/ActRaiserRecomp-unsigned.ipa`. It requires signing
and provisioning before installation. The Simulator app has a separate
ad hoc signature that works only in Simulator.

## Update and troubleshoot

- **After pulling changes**, run `git submodule update --init --recursive snesrecomp-go`
  again. Repeat your build command for ordinary source edits.
- **After recompiler or bank configuration changes**, regenerate the game
  code with `python3 tools/ios/build.py simulator --regen`. Substitute
  `device` or `xcode` for the other targets. If you keep your ROM outside
  the checkout, add `--rom "/absolute/path/to/game.sfc"`. For Xcode,
  keep the same `IOS_BUNDLE_ID` environment variable.
- **If the build runs low on memory**, try `CMAKE_BUILD_PARALLEL_LEVEL=2 make ios`
  or use the same prefix with `make ios-sim`.
- **If Xcode reports a bundle ID conflict**, choose a unique ID and repeat
  the project generation step. Check the team in **Signing & Capabilities**.
- **If the game stops**, record the last screen, device model, iOS and Xcode
  versions, and the output of `git rev-parse --short HEAD`. Include those
  details and the relevant error text in a [bug report](https://github.com/DerrickGold/ar-recomp/issues).

The app stores settings, saves and logs in its Application Support directory.
Deleting the installed app removes its local data. The build cache and
generated Xcode project live separately under `build/ios/` on your Mac.

## Scope and verification

The app uses SDL UIKit, Metal, landscape orientation and the existing virtual
gamepad. This experiment omits enhanced SDL_ttf text, imported games, mod
installation, Workshop and the Builder helper. As in the Android preview,
generation uses `--allow-stubs`. Unresolved execution paths can still stop
the game.

The build applies a Simulator-only change to the pinned SDL source. The
virtual Metal device lacks the GPU family identifier SDL expects on a phone,
so Simulator tries creating the Metal pipelines directly. Physical phones
retain SDL's hardware check.

### Repeat the gameplay smoke test

On an arm64 iPhone 17 Simulator running iOS 27.2 with Xcode 27.2, a normal
launch rendered Save Manager. To test the game loop separately, use a
disposable simulator. The following command selects a separate save path
and sends scripted Start presses to get past the title screen.

```sh
SIMCTL_CHILD_AR_ENABLE_RUN_DIR=1 \
SIMCTL_CHILD_AR_SAVE_NATIVE_PATH=saves/ios-test.srm \
SIMCTL_CHILD_AR_FORCE_INPUT_MASK=8 \
SIMCTL_CHILD_AR_FORCE_PULSES=180,360,500,720,900,1200 \
make ios-sim INSTALL=1
```

The test reached the opening name prompt. Launch again without those variables
to restore normal input and save selection. Physical touch, controller input,
audio quality and a full playthrough still need verification.
