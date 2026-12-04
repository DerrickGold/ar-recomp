#!/usr/bin/env bash
# Fail unless every ELF file loads on 16 KB page-size Android devices:
#
#   tools/android/check-page-alignment.sh LLVM-READELF FILE...
#
# Each LOAD segment must be aligned to at least 16 KB (64 KB also passes). A
# 4 KB-aligned library or program works on today's 4 KB-page phones but fails
# to load on 16 KB ones (Android 15+), so the APK builds refuse to ship one.
set -euo pipefail

[[ $# -ge 2 ]] || { echo "usage: $0 LLVM-READELF FILE..." >&2; exit 2; }
READELF=$1
shift
[[ -x "$READELF" ]] || { echo "check-page-alignment: not executable: $READELF" >&2; exit 2; }
status=0
for file in "$@"; do
  aligns=$("$READELF" -lW "$file" | awk '$1 == "LOAD" {print $NF}' | sort -u)
  [[ -n "$aligns" ]] || { echo "check-page-alignment: no LOAD segments: $file" >&2; status=1; continue; }
  for align in $aligns; do
    if (( align < 16384 )); then
      echo "check-page-alignment: $(basename "$file") has $align-byte LOAD alignment; 16 KB page devices cannot load it" >&2
      status=1
    fi
  done
done
exit $status
