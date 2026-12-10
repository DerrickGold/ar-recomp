#!/bin/bash
set -euo pipefail

if [[ $(uname -s) != Darwin ]]; then
  echo 'The Metal display-link SDL build requires macOS.' >&2
  exit 1
fi

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
out=${1:-"$root/build/macos-display-link-sdl"}
arch=${2:-$(uname -m)}
case "$arch" in
  arm64|x86_64) ;;
  *) echo "Unsupported macOS architecture: $arch" >&2; exit 1 ;;
esac
cache=${3:-"$out"}
mkdir -p "$out"
mkdir -p "$cache"
out=$(cd -- "$out" && pwd)
version=3.4.20
archive="$cache/SDL3-$version.tar.gz"
expected_sha=f3bb06f55bed9557227a700af2ea62e49497ebdf58037732a731a5fb3ef8581f
if [[ ! -f "$archive" ]]; then
  download=$(mktemp "$archive.XXXXXX")
  trap 'rm -f -- "$download"' EXIT
  curl --fail --location --silent --show-error --retry 2 \
    "https://github.com/libsdl-org/SDL/releases/download/release-$version/SDL3-$version.tar.gz" \
    -o "$download"
  printf '%s  %s\n' "$expected_sha" "$download" | shasum -a 256 --check
  mv "$download" "$archive"
fi
printf '%s  %s\n' "$expected_sha" "$archive" | shasum -a 256 --check

source_dir="$out/SDL3-$version"
patch_file="$root/tools/patches/sdl-$version-metal-display-link.patch"
if [[ ! -d "$source_dir" ]]; then
  tar -xzf "$archive" -C "$out"
fi
if ! patch --dry-run -f -R -s -p1 -d "$source_dir" < "$patch_file" >/dev/null 2>&1; then
  patch --dry-run -f -s -p1 -d "$source_dir" < "$patch_file"
  patch -f -s -p1 -d "$source_dir" < "$patch_file"
fi

cmake -S "$source_dir" -B "$out/sdl-build" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES="$arch" -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0 \
  -DSDL_SHARED=ON -DSDL_STATIC=OFF \
  -DSDL_TESTS=OFF -DSDL_TEST_LIBRARY=OFF
cmake --build "$out/sdl-build" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-8}"
cmake --install "$out/sdl-build" --prefix "$out/sdk"
printf '%s\n' "$out/sdk/lib"
