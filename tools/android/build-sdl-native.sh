#!/usr/bin/env bash
# Shared by the standalone APK and the on-device Builder.

build_patched_android_sdl() {
  local archive=$1 patch_file=$2 ndk=$3 abi=$4 out=$5
  local -a generator=()
  if command -v ninja >/dev/null; then
    generator=(-G Ninja)
  fi

  mkdir -p "$out"
  tar -xzf "$archive" -C "$out" --strip-components 1
  patch -d "$out" -p1 -i "$patch_file"
  cmake -S "$out" -B "$out/build" "${generator[@]}" \
    -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI="$abi" -DANDROID_PLATFORM=android-28 \
    -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON -DCMAKE_BUILD_TYPE=Release \
    -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF
  cmake --build "$out/build" --target SDL3-shared --parallel 8
}
