#!/usr/bin/env bash
# The Android Builder: one APK that runs the Builder/Workshop on the phone and
# builds the game there from the player's own ROM. Unlike build-apk.sh it
# carries no ROM and no prebuilt game; it carries the build inputs and the
# compiler instead:
#
#   lib/arm64-v8a/  libbuilder.so, libsnesbuild.so  the Go tools (GOOS=android)
#                   libzig.so                       the pinned aarch64-linux Zig
#                   libSDL3.so, libSDL3_ttf.so      SDL for the game to link and load
#                                                   (both built from source)
#   assets/         builder-payload.zip             utils/ (the desktop release's
#                                                   authored files, from
#                                                   installer/packaging/utils-content.cmake),
#                                                   Zig's trimmed lib, the NDK
#                                                   sysroot slice, the SDL headers
#                                                   and every bundled notice
#                   builder-payload.id              its SHA-256 and unpacked size
#
# Development (the default): a debug build, package ...builder.debug, so it
# installs beside a released copy. Written to build/android-builder/.
#
#   tools/android/build-builder-apk.sh [--install]
#
# Release (make release-android-arm64): a release build signed with the
# project's release key (docs/android.md, "Releasing the Android Builder"),
# checked against the pinned certificate in release-certificate.sha256, and
# written with its checksum to --output.
#
#   tools/android/build-builder-apk.sh --release --version V --version-code N \
#       --output DIR [--work DIR] [--cache DIR] [--host-toolchain DIR]
#
# Needs Go, CMake, zip, a JDK 17+, and the Android SDK (build-tools below) and
# NDK. Programs ship as lib*.so because Android runs files only from the
# extracted native library folder.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
INSTALL=0
RELEASE=0
VERSION=""
VERSION_CODE=""
OUTPUT=""
WORK=$ROOT/build/android-builder
CACHE=$ROOT/build/android/cache
HOST_TOOLCHAIN=$ROOT/build/toolchain
while [[ $# -gt 0 ]]; do
  case "$1" in
    --install) INSTALL=1; shift ;;
    --release) RELEASE=1; shift ;;
    --version) VERSION=$2; shift 2 ;;
    --version-code) VERSION_CODE=$2; shift 2 ;;
    --output) OUTPUT=$2; shift 2 ;;
    --work) WORK=$2; shift 2 ;;
    --cache) CACHE=$2; shift 2 ;;
    --host-toolchain) HOST_TOOLCHAIN=$2; shift 2 ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done
die() { echo "build-builder-apk: $*" >&2; exit 2; }
if [[ $RELEASE -eq 1 ]]; then
  [[ $INSTALL -eq 0 ]] || die "--install is for development builds"
  [[ "$VERSION" =~ ^[A-Za-z0-9][A-Za-z0-9._+-]*$ ]] || die "--release needs --version (letters, digits, . _ + -)"
  [[ "$VERSION_CODE" =~ ^[1-9][0-9]{0,9}$ && $VERSION_CODE -le 2100000000 ]] || \
    die "--release needs --version-code between 1 and 2100000000"
  [[ -n "$OUTPUT" ]] || die "--release needs --output"
else
  [[ -z "$VERSION$VERSION_CODE$OUTPUT" ]] || die "--version, --version-code and --output need --release"
  VERSION=$(git -C "$ROOT" describe --tags --always --dirty 2>/dev/null || echo 0.0.0-dev)
  VERSION_CODE=1
fi

TARGET=aarch64-linux-android.29
ABI=arm64-v8a
NDK_VERSION=28.2.13676358
BUILD_TOOLS_VERSION=35.0.0
# Pins shared with build-apk.sh.
SDL_VERSION=3.4.12
SDL_ANDROID_SHA=21e60b78542c05afb81df015d0f8f8cb30e57fcafebaf2dbc38cb62ba92d6198
SDL_SOURCE_SHA=f07b958a9ac5020fb7a44cadb957f658b2149c3c8abb4f63145fac9303249db7
# The linux/arm64 pin in snesrecomp-go/internal/toolchain/toolchain.go. The
# static Linux Zig runs on Android unmodified.
ZIG_VERSION=0.16.0
ZIG_ARCHIVE=zig-aarch64-linux-$ZIG_VERSION.tar.xz
ZIG_SHA=ea4b09bfb22ec6f6c6ceac57ab63efb6b46e17ab08d21f69f3a48b38e1534f17

case "$(uname -s)" in
  Darwin) NDK_HOST=darwin-x86_64; DEFAULT_SDK=$HOME/Library/Android/sdk ;;
  Linux) NDK_HOST=linux-x86_64; DEFAULT_SDK=$HOME/Android/Sdk ;;
  *) die "unsupported host" ;;
esac
ANDROID_HOME=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$DEFAULT_SDK}}
NDK=$ANDROID_HOME/ndk/$NDK_VERSION
BUILD_TOOLS=$ANDROID_HOME/build-tools/$BUILD_TOOLS_VERSION
SYSROOT=$NDK/toolchains/llvm/prebuilt/$NDK_HOST/sysroot
[[ -d "$SYSROOT" ]] || die "NDK $NDK_VERSION not found under $ANDROID_HOME (set ANDROID_HOME)"
if [[ $RELEASE -eq 1 ]]; then
  [[ -x "$BUILD_TOOLS/apksigner" ]] || die "build-tools $BUILD_TOOLS_VERSION not found under $ANDROID_HOME"
fi
# shellcheck source=tools/android/java-env.sh
source "$ROOT/tools/android/java-env.sh"
ar_select_jdk build-builder-apk || exit 2
export ANDROID_HOME
for tool in go cmake zip unzip curl; do
  command -v "$tool" >/dev/null || die "missing $tool"
done

PROJECT=$WORK/project
STAGE=$WORK/payload
JNI=$WORK/jni
mkdir -p "$CACHE"

sha256() {  # file -> hex digest
  if command -v sha256sum >/dev/null; then sha256sum "$1"; else shasum -a 256 "$1"; fi | cut -c1-64
}

fetch() {  # url sha256 -> cached path
  local url=$1 sha=$2 out
  out=$CACHE/$(basename "$1")
  if [[ ! -f "$out" || "$(sha256 "$out")" != "$sha" ]]; then
    curl -fsSL "$url" -o "$out.part"
    [[ "$(sha256 "$out.part")" == "$sha" ]] || die "checksum mismatch for $url"
    mv "$out.part" "$out"
  fi
  echo "$out"
}

SDL_ZIP=$(fetch "https://github.com/libsdl-org/SDL/releases/download/release-$SDL_VERSION/SDL3-devel-$SDL_VERSION-android.zip" $SDL_ANDROID_SHA)
SDL_SRC=$(fetch "https://github.com/libsdl-org/SDL/releases/download/release-$SDL_VERSION/SDL3-$SDL_VERSION.tar.gz" $SDL_SOURCE_SHA)
ZIG_TAR=$(fetch "https://ziglang.org/download/$ZIG_VERSION/$ZIG_ARCHIVE" $ZIG_SHA)

rm -rf "$WORK"
mkdir -p "$WORK/aar/sdl" "$JNI" "$STAGE"
unzip -qo "$SDL_ZIP" "SDL3-$SDL_VERSION.aar" -d "$WORK/aar"
unzip -qo "$WORK/aar/SDL3-$SDL_VERSION.aar" -d "$WORK/aar/sdl"
# shellcheck source=tools/android/build-sdl-native.sh
source "$ROOT/tools/android/build-sdl-native.sh"
SDL_NATIVE="$WORK/sdl-native"
build_patched_android_sdl "$SDL_SRC" "$ROOT/tools/android/patches/sdl3-vulkan-pipeline-cache.patch" \
  "$NDK" "$ABI" "$SDL_NATIVE"
cp "$SDL_NATIVE/build/libSDL3.so" "$JNI/"
# SDL3_ttf from source: the official 3.2.2 AAR is not 16 KB page-aligned.
"$ROOT/tools/android/build-sdl-ttf.sh" --ndk "$NDK" \
  --sdl-include "$WORK/aar/sdl/prefab/modules/SDL3-Headers/include" \
  --sdl-lib "$JNI/libSDL3.so" --cache "$CACHE" --out "$WORK/sdl-ttf"
cp "$WORK/sdl-ttf/lib/libSDL3_ttf.so" "$JNI/"

# --- Programs -----------------------------------------------------------------
go -C "$ROOT/installer" generate -run 'cmd/glyphs' ./internal/builder
GOFLAGS_ANDROID=(-trimpath -ldflags "-s -w -X main.version=$VERSION")
GOOS=android GOARCH=arm64 CGO_ENABLED=0 go build -C "$ROOT/installer" "${GOFLAGS_ANDROID[@]}" \
  -o "$JNI/libbuilder.so" ./cmd/actraiser-builder
GOOS=android GOARCH=arm64 CGO_ENABLED=0 go build -C "$ROOT/snesrecomp-go" "${GOFLAGS_ANDROID[@]}" \
  -o "$JNI/libsnesbuild.so" ./cmd/snesbuild
go build -C "$ROOT/snesrecomp-go" -o "$WORK/snesbuild-host" ./cmd/snesbuild

mkdir -p "$WORK/zig"
tar -xJf "$ZIG_TAR" -C "$WORK/zig" --strip-components 1
cp "$WORK/zig/zig" "$JNI/libzig.so"

# --- Payload ------------------------------------------------------------------
# utils/: the authored files every desktop package installs, from the same
# rules (installer/packaging/utils-content.cmake).
cmake -S "$ROOT/installer/packaging/android-utils" -B "$WORK/utils-build" >/dev/null
cmake --install "$WORK/utils-build" --prefix "$STAGE" >/dev/null
U=$STAGE/utils

# Notices for what this APK adds beyond the desktop package's utils/.
L=$U/licenses
mkdir -p "$L/SDL3" "$L/SDL3_ttf" "$L/zig" "$L/go" "$L/android-ndk"
unzip -p "$SDL_ZIP" LICENSE.txt > "$L/SDL3/LICENSE.txt"
cp "$WORK/sdl-ttf/LICENSE.txt" "$L/SDL3_ttf/LICENSE.txt"
cp "$ROOT"/installer/packaging/licenses/sdl-ttf/* "$L/SDL3_ttf/"
tar -xJf "$ZIG_TAR" -O "zig-aarch64-linux-$ZIG_VERSION/LICENSE" > "$L/zig/LICENSE"
GOROOT_DIR=$(go env GOROOT)
for license in "$GOROOT_DIR/LICENSE" "$GOROOT_DIR/../LICENSE"; do
  [[ -f "$license" ]] && { cp "$license" "$L/go/LICENSE"; break; }
done
[[ -f "$L/go/LICENSE" ]] || die "Go's LICENSE not found beside $GOROOT_DIR"
cp "$NDK/NOTICE" "$L/android-ndk/NOTICE"
find "$STAGE" -name .DS_Store -delete

# The vended runtime archive for the phone's game link, cross-built here with
# the host Zig against the same NDK sysroot the phone uses.
LIBC_FILE=$WORK/android-libc.txt
printf 'include_dir=%s\nsys_include_dir=%s\ncrt_dir=%s\nmsvc_lib_dir=\nkernel32_lib_dir=\ngcc_dir=\n' \
  "$SYSROOT/usr/include" "$SYSROOT/usr/include/aarch64-linux-android" \
  "$SYSROOT/usr/lib/aarch64-linux-android/29" > "$LIBC_FILE"
# The host Zig: $SNESBUILD_ZIG, else --host-toolchain (fetched when missing).
# Built outside the stage: its object cache must not ship.
ZIG_LIBC=$LIBC_FILE "$WORK/snesbuild-host" runtime archive \
  --runtime-dir "$ROOT/snesrecomp-go/runtime" --target "$TARGET" \
  --cache-dir "$HOST_TOOLCHAIN" --optimize=-O2 \
  --output "$WORK/runtime-sdk/lib/$TARGET/libsnesrecomp_runtime.a"
# The isolated runtime for optional native games (the ActRaiser 2 module):
# hidden symbols and its own copy of the runner state.
ZIG_LIBC=$LIBC_FILE "$WORK/snesbuild-host" runtime archive \
  --runtime-dir "$ROOT/snesrecomp-go/runtime" --target "$TARGET" \
  --cache-dir "$HOST_TOOLCHAIN" --optimize=-O2 --private-module \
  --output "$WORK/runtime-sdk/lib/$TARGET/libsnesrecomp_runtime_module.a"
mkdir -p "$U/snesrecomp-go/runtime/lib/$TARGET"
cp "$WORK/runtime-sdk/lib/$TARGET/libsnesrecomp_runtime.a" \
   "$WORK/runtime-sdk/lib/$TARGET/libsnesrecomp_runtime_module.a" "$U/snesrecomp-go/runtime/lib/$TARGET/"

# Zig's library trimmed for Android: no Zig-provided libc at all, since
# bionic comes from the sysroot slice through ZIG_LIBC (see trim.go).
"$WORK/snesbuild-host" toolchain trim --goos android --goarch arm64 --dir "$WORK/zig"
cp -R "$WORK/zig/lib" "$STAGE/ziglib"
mkdir -p "$STAGE/sysroot/usr/lib/aarch64-linux-android"
cp -R "$SYSROOT/usr/include" "$STAGE/sysroot/usr/"
cp -R "$SYSROOT/usr/lib/aarch64-linux-android/29" "$STAGE/sysroot/usr/lib/aarch64-linux-android/"
mkdir -p "$STAGE/sdl-include"
cp -R "$WORK/aar/sdl/prefab/modules/SDL3-Headers/include/SDL3" "$STAGE/sdl-include/"
cp -R "$WORK/sdl-ttf/include/SDL3_ttf" "$STAGE/sdl-include/"

# One stored zip in a stable order with fixed timestamps, so the same inputs
# give the same bytes; its digest is the Builder's input identity.
PAYLOAD_ZIP=$WORK/builder-payload.zip
find "$STAGE" -exec env TZ=UTC touch -h -t 202001010000 {} +
(cd "$STAGE" && find . -type f | sed 's|^\./||' | LC_ALL=C sort | TZ=UTC zip -q -0 -X "$PAYLOAD_ZIP" -@)
PAYLOAD_ID=$(sha256 "$PAYLOAD_ZIP")
PAYLOAD_BYTES=$(find "$STAGE" -type f -print0 | xargs -0 cat | wc -c | tr -d ' ')

# --- Gradle -------------------------------------------------------------------
cp -R "$ROOT/tools/android/builder-project" "$PROJECT"
cp -R "$ROOT/tools/android/shared/java/." "$PROJECT/app/src/main/java/"
tar -xzf "$SDL_SRC" -C "$WORK" "SDL3-$SDL_VERSION/android-project/gradlew" \
  "SDL3-$SDL_VERSION/android-project/gradle"
cp -R "$WORK/SDL3-$SDL_VERSION/android-project/gradlew" \
  "$WORK/SDL3-$SDL_VERSION/android-project/gradle" "$PROJECT/"
mkdir -p "$PROJECT/app/libs" "$PROJECT/app/src/main/jniLibs/$ABI" \
  "$PROJECT/app/src/main/assets" "$PROJECT/app/src/main/res/mipmap-xxxhdpi"
cp "$WORK/aar/sdl/classes.jar" "$PROJECT/app/libs/sdl3-classes.jar"
# Every library and program must load on 16 KB page-size devices.
"$ROOT/tools/android/check-page-alignment.sh" \
  "$NDK/toolchains/llvm/prebuilt/$NDK_HOST/bin/llvm-readelf" "$JNI"/*.so
cp "$JNI"/*.so "$PROJECT/app/src/main/jniLibs/$ABI/"
cp "$PAYLOAD_ZIP" "$PROJECT/app/src/main/assets/"
printf '%s\n%s\n' "$PAYLOAD_ID" "$PAYLOAD_BYTES" > "$PROJECT/app/src/main/assets/builder-payload.id"
cp "$ROOT/installer/internal/appicons/assets/builder/256.png" \
  "$PROJECT/app/src/main/res/mipmap-xxxhdpi/ic_launcher.png"

GRADLE_VERSION=(-ParVersionName="$VERSION" -ParVersionCode="$VERSION_CODE")
if [[ $RELEASE -eq 0 ]]; then
  (cd "$PROJECT" && ./gradlew --quiet assembleDebug "${GRADLE_VERSION[@]}")
  APK=$WORK/ActRaiserBuilder-debug.apk
  cp "$PROJECT/app/build/outputs/apk/debug/app-debug.apk" "$APK"
  echo "payload: $(du -h "$PAYLOAD_ZIP" | cut -f1) ($PAYLOAD_ID)"
  echo "APK: $APK ($(du -h "$APK" | cut -f1))"
  if [[ $INSTALL -eq 1 ]]; then
    "$ANDROID_HOME/platform-tools/adb" install -r "$APK"
    "$ANDROID_HOME/platform-tools/adb" shell am start -n \
      io.github.derrickgold.arrecomp.builder.debug/io.github.derrickgold.arrecomp.builder.BuilderActivity
  fi
  exit 0
fi

# --- Release: sign, check, publish -------------------------------------------
(cd "$PROJECT" && ./gradlew --quiet assembleRelease "${GRADLE_VERSION[@]}")
"$ROOT/tools/android/sign-release-apk.sh" \
  "$PROJECT/app/build/outputs/apk/release/app-release-unsigned.apk" \
  "$WORK/signed.apk" "$VERSION" "$VERSION_CODE"
NAME=ActRaiserRecompBuilder-$VERSION-android-arm64.apk
mkdir -p "$OUTPUT"
cp "$WORK/signed.apk" "$OUTPUT/$NAME.part"
mv "$OUTPUT/$NAME.part" "$OUTPUT/$NAME"
printf '%s  %s\n' "$(sha256 "$OUTPUT/$NAME")" "$NAME" > "$OUTPUT/$NAME.sha256"
echo "payload: $(du -h "$PAYLOAD_ZIP" | cut -f1) ($PAYLOAD_ID)"
echo "APK: $OUTPUT/$NAME ($(du -h "$OUTPUT/$NAME" | cut -f1)), versionCode $VERSION_CODE"
