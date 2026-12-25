#!/bin/sh
# Mount phase; with-linux-sdk-volume.py holds the inherited OS lock.
set -eu
cache=$1
shift
image="$cache/linux-sdk.sparseimage"
attached=0
attempted_attach=0
volume=
hdiutil() {
    # Disk-image daemons must not inherit the mount guard. The short-lived
    # Python relay retains it until hdiutil returns, then closes it normally.
    python3 -c 'import subprocess, sys; sys.exit(subprocess.call(["hdiutil", *sys.argv[1:]], close_fds=True))' "$@"
}
image_is_attached() {
    listing=$(hdiutil info) || return 2
    printf '%s\n' "$listing" | grep -Fxq "image-path      : $image"
}
detach_failed() {
    echo "Could not confirm detach of $image; the next release will retry cleanup before using it." >&2
    exit 1
}
cleanup() {
    result=$?
    trap - EXIT
    trap '' HUP INT TERM PIPE
    if test "$attempted_attach" = 1; then
        if test "$attached" = 1 || image_is_attached; then
            hdiutil detach "$volume" || detach_failed
        elif test "$?" -ne 1; then
            detach_failed
        fi
    fi
    if test -n "$volume"; then rmdir "$volume"; fi
    exit "$result"
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
if image_is_attached; then
    echo "Linux SDK image is already attached: $image" >&2
    exit 1
elif test "$?" -ne 1; then
    echo "Could not inspect disk images before attaching $image" >&2
    exit 1
fi
if test ! -e "$image"; then
    hdiutil create -size 12g -fs 'Case-sensitive APFS' -type SPARSE \
        -volname ActRaiserBuilderLinuxSDK "$image"
fi
volume=$(mktemp -d /tmp/actraiser-linux-sdk.XXXXXXXX)
volume=$(CDPATH='' cd -- "$volume" && pwd -P)
attempted_attach=1
hdiutil attach "$image" -nobrowse -owners off -mountpoint "$volume"
attached=1
BUILDER_LINUX_SDK_VOLUME="$volume" "$@"
