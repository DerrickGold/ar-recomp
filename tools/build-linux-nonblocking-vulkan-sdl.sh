#!/bin/bash
set -euo pipefail

if [[ $(uname -s) != Linux ]]; then
  echo 'The nonblocking Vulkan SDL build requires a Linux build host.' >&2
  exit 1
fi

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
out=${1:-"$root/build/linux-nonblocking-vulkan-sdl"}
if [[ $# -gt 0 ]]; then shift; fi
mkdir -p "$out"
out=$(cd -- "$out" && pwd)
version=3.4.18
archive="$out/SDL3-$version.tar.gz"
sha=9c75cf16330322c217dedd2e0609f1124f1b54b8633e763467b4684d0f4334a3
if [[ ! -f "$archive" ]]; then
  download=$(mktemp "$archive.XXXXXX")
  trap 'rm -f -- "$download"' EXIT
  curl --fail --location --silent --show-error --retry 2 \
    "https://github.com/libsdl-org/SDL/releases/download/release-$version/SDL3-$version.tar.gz" \
    -o "$download"
  printf '%s  %s\n' "$sha" "$download" | sha256sum --check
  mv "$download" "$archive"
fi
printf '%s  %s\n' "$sha" "$archive" | sha256sum --check

source_dir="$out/SDL3-$version"
patch_file="$root/tools/patches/sdl-$version-vulkan-nonblocking-acquire.patch"
if [[ ! -d "$source_dir" ]]; then
  tar -xzf "$archive" -C "$out"
fi
if ! patch --dry-run -f -R -s -p1 -d "$source_dir" < "$patch_file" >/dev/null 2>&1; then
  patch --dry-run -f -s -p1 -d "$source_dir" < "$patch_file"
  patch -f -s -p1 -d "$source_dir" < "$patch_file"
fi

cmake -S "$source_dir" -B "$out/sdl-build" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_LIBDIR=lib -DSDL_SHARED=ON -DSDL_STATIC=OFF \
  -DSDL_TESTS=OFF -DSDL_TEST_LIBRARY=OFF "$@"
cmake --build "$out/sdl-build" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-8}"
cmake --install "$out/sdl-build" --prefix "$out/sdk"
printf '%s\n' "$out/sdk/lib"
