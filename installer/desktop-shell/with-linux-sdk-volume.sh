#!/bin/sh
# Serialize the case-sensitive SDK image with a process-held operating-system lock.
set -eu
exec python3 "$(dirname "$0")/with-linux-sdk-volume.py" "$@"
