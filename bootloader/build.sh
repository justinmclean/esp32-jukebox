#!/bin/bash
# ESP-IDF refuses to build in a path containing spaces, so build a copy
# in a temp folder and bring bootloader.bin back here.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
TMP="$(mktemp -d /tmp/cores3-bl.XXXXXX)"
mkdir -p "$TMP/firmware"
cp "$HERE/../firmware/partitions.csv" "$TMP/firmware/"
rsync -a --exclude .pio --exclude bootloader.bin "$HERE/" "$TMP/bootloader/"
(cd "$TMP/bootloader" && pio run)
cp "$TMP/bootloader/.pio/build/cores3/bootloader.bin" "$HERE/bootloader.bin"
rm -rf "$TMP"
echo "Wrote $HERE/bootloader.bin"
