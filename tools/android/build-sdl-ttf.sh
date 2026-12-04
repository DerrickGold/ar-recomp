#!/usr/bin/env bash
# SDL3_ttf for Android arm64, built from its pinned source release with 16 KB
# page alignment:
#
#   tools/android/build-sdl-ttf.sh --ndk DIR --sdl-include DIR --sdl-lib libSDL3.so \
#       --cache DIR --out DIR
#
# Why not SDL3_ttf's official Android AAR: its 3.2.2 libSDL3_ttf.so has 4 KB
# LOAD alignment, so it cannot load on 16 KB page-size devices. Upstream fixed
# its release build in git (libsdl-org/SDL_ttf#621) but has not released it.
# This builds the same 3.2.2 source, its same vendored FreeType, HarfBuzz and
# PlutoSVG/PlutoVG commits, and its release CMake options (release-info.json),
# with the pinned NDK and -z max-page-size=16384. Switch back to the official
# AAR once a release ships with 16 KB alignment.
#
# OUT receives lib/libSDL3_ttf.so, include/SDL3_ttf/ and LICENSE.txt. The
# result is cached in CACHE, keyed by this script, the NDK and libSDL3.so; a
# build takes about half a minute and needs CMake (Ninja if available).
set -euo pipefail

NDK="" SDL_INCLUDE="" SDL_LIB="" CACHE="" OUT=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --ndk) NDK=$2; shift 2 ;;
    --sdl-include) SDL_INCLUDE=$2; shift 2 ;;
    --sdl-lib) SDL_LIB=$2; shift 2 ;;
    --cache) CACHE=$2; shift 2 ;;
    --out) OUT=$2; shift 2 ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done
die() { echo "build-sdl-ttf: $*" >&2; exit 2; }
[[ -f "$NDK/build/cmake/android.toolchain.cmake" ]] || die "--ndk must be an Android NDK"
[[ -f "$SDL_INCLUDE/SDL3/SDL.h" ]] || die "--sdl-include must hold SDL3/SDL.h"
[[ -f "$SDL_LIB" ]] || die "--sdl-lib must be libSDL3.so"
[[ -n "$CACHE" && -n "$OUT" ]] || die "--cache and --out are required"
command -v cmake >/dev/null || die "missing cmake"
HERE=$(cd "$(dirname "$0")" && pwd)

VERSION=3.2.2
SOURCE_SHA=63547d58d0185c833213885b635a2c0548201cc8f301e6587c0be1a67e1e045d
# The external/ submodule commits of the release-3.2.2 tag, and the SHA-256 of
# GitHub's archive of each (installer/packaging/licenses/sdl-ttf/README.md
# lists the same commits for the notices).
EXTERNALS=(
  "freetype 9973564cfa63763a3e4ac67c09147899539b1e07 026a05a49d114a1235d2926f4c03a9330e4b1a6efe7c217ec9607904c32907d4"
  "harfbuzz 564bf9818a18709776856533829c0c04950773d6 a448dd6c22d8e1e1cf39438c662251c1f97f810b8780eed4a6d6ada948c99ddc"
  "plutosvg 2983eb6919feea272d793bc386384e3f5b97b03c cd416a2bbc63f5ca9c7a3582ce0c06e69e15b6087aef991cf36c38f68851dc17"
  "plutovg 3e6f922f453da1c9e7d1d7f66cac1d9724a18b47 491ee12761688a61f98bf956fa858d4610d106ade950e0530f5b19ce195d0164"
)

sha256() {
  if command -v sha256sum >/dev/null; then sha256sum "$1"; else shasum -a 256 "$1"; fi | cut -c1-64
}
fetch() {  # url sha256 name -> cached path
  local url=$1 sha=$2 out=$CACHE/$3
  if [[ ! -f "$out" || "$(sha256 "$out")" != "$sha" ]]; then
    curl -fsSL "$url" -o "$out.part"
    [[ "$(sha256 "$out.part")" == "$sha" ]] || die "checksum mismatch for $url"
    mv "$out.part" "$out"
  fi
  echo "$out"
}

mkdir -p "$CACHE"
NDK_REVISION=$(sed -n 's/^Pkg.Revision *= *//p' "$NDK/source.properties")
KEY_FILE=$(mktemp)
trap 'rm -f "$KEY_FILE"' EXIT
{ sha256 "$0"; echo "$NDK_REVISION"; sha256 "$SDL_LIB"; } > "$KEY_FILE"
KEY=$(sha256 "$KEY_FILE" | cut -c1-16)
BUILT=$CACHE/sdl3_ttf-$VERSION-$KEY

if [[ ! -f "$BUILT/lib/libSDL3_ttf.so" ]]; then
  SOURCE=$(fetch "https://github.com/libsdl-org/SDL_ttf/releases/download/release-$VERSION/SDL3_ttf-$VERSION.tar.gz" \
    $SOURCE_SHA "SDL3_ttf-$VERSION.tar.gz")
  SCRATCH=$CACHE/sdl3_ttf-$VERSION-$KEY.part
  rm -rf "$SCRATCH"
  mkdir -p "$SCRATCH"
  tar -xzf "$SOURCE" -C "$SCRATCH"
  SRC=$SCRATCH/SDL3_ttf-$VERSION
  for external in "${EXTERNALS[@]}"; do
    read -r name commit sha <<<"$external"
    archive=$(fetch "https://github.com/libsdl-org/$name/archive/$commit.tar.gz" "$sha" "$name-$commit.tar.gz")
    rm -rf "${SRC:?}/external/$name"
    mkdir -p "$SRC/external/$name"
    tar -xzf "$archive" -C "$SRC/external/$name" --strip-components 1
  done
  # SDL_ttf skips find_package(SDL3) when these targets exist; define them
  # from the SDL3 Android library the APK ships.
  cat > "$SCRATCH/sdl3-targets.cmake" <<'EOF'
if(NOT TARGET SDL3::Headers)
    add_library(SDL3::Headers INTERFACE IMPORTED)
    set_target_properties(SDL3::Headers PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${AR_SDL3_INCLUDE}")
    add_library(SDL3::SDL3-shared SHARED IMPORTED)
    set_target_properties(SDL3::SDL3-shared PROPERTIES
        IMPORTED_LOCATION "${AR_SDL3_LIB}" INTERFACE_LINK_LIBRARIES SDL3::Headers)
endif()
EOF
  GENERATOR=()
  command -v ninja >/dev/null && GENERATOR=(-G Ninja)
  echo "building SDL3_ttf $VERSION for arm64-v8a (16 KB pages)"
  # The release-info.json Android options, plus 16 KB alignment.
  cmake -S "$SRC" -B "$SCRATCH/build" "${GENERATOR[@]}" \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 \
    -DANDROID_USE_LEGACY_TOOLCHAIN_FILE=OFF \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    "-DCMAKE_C_FLAGS=-ffile-prefix-map=$SRC=/src/SDL3_ttf" \
    "-DCMAKE_CXX_FLAGS=-ffile-prefix-map=$SRC=/src/SDL3_ttf" \
    -DCMAKE_SHARED_LINKER_FLAGS=-Wl,-z,max-page-size=16384 \
    -DCMAKE_PROJECT_INCLUDE="$SCRATCH/sdl3-targets.cmake" \
    -DAR_SDL3_INCLUDE="$SDL_INCLUDE" -DAR_SDL3_LIB="$SDL_LIB" \
    -DCMAKE_INSTALL_PREFIX="$SCRATCH/install" -DCMAKE_INSTALL_LIBDIR=lib \
    -DSDLTTF_HARFBUZZ=ON -DSDLTTF_SAMPLES=OFF -DSDLTTF_VENDORED=ON >"$SCRATCH/configure.log" 2>&1 || \
    { tail -20 "$SCRATCH/configure.log" >&2; die "configure failed"; }
  cmake --build "$SCRATCH/build" >"$SCRATCH/build.log" 2>&1 || \
    { tail -20 "$SCRATCH/build.log" >&2; die "build failed"; }
  cmake --install "$SCRATCH/build" >/dev/null
  READELF=$(echo "$NDK"/toolchains/llvm/prebuilt/*/bin/llvm-readelf)
  "$HERE/check-page-alignment.sh" "$READELF" "$SCRATCH/install/lib/libSDL3_ttf.so"
  rm -rf "$BUILT"
  mkdir -p "$BUILT/lib" "$BUILT/include"
  cp "$SCRATCH/install/lib/libSDL3_ttf.so" "$BUILT/lib/"
  cp -R "$SCRATCH/install/include/SDL3_ttf" "$BUILT/include/"
  cp "$SRC/LICENSE.txt" "$BUILT/"
  rm -rf "$SCRATCH"
fi

rm -rf "$OUT"
mkdir -p "$(dirname "$OUT")"
cp -R "$BUILT" "$OUT"
