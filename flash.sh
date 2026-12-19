#!/bin/bash
# Flash Jukebox, its partition table and the custom bootloader to a CoreS3.
# Usage: ./flash.sh [port]   (default: first /dev/cu.usbmodem*)
set -euo pipefail
cd "$(dirname "$0")"

PORT="${1:-$(ls /dev/cu.usbmodem* 2>/dev/null | head -1)}"
[ -n "$PORT" ] || { echo "No CoreS3 found on USB"; exit 1; }
ESPTOOL="$HOME/.platformio/packages/tool-esptool/esptool"

BOOT=bootloader/bootloader.bin
PARTS=firmware/.pio/build/cores3/partitions.bin
APP=firmware/.pio/build/cores3/firmware.bin
for f in "$BOOT" "$PARTS" "$APP"; do
  [ -f "$f" ] || { echo "Missing $f: run pio run in firmware/ and bootloader/build.sh"; exit 1; }
done

"$ESPTOOL" --chip esp32s3 --port "$PORT" -b 921600 --after no-reset erase-region 0xE000 0x2000
"$ESPTOOL" --chip esp32s3 --port "$PORT" -b 921600 --before no-reset --after no-reset erase-region 0xFF0000 0x10000  # stale coredump
"$ESPTOOL" --chip esp32s3 --port "$PORT" -b 921600 --before no-reset write-flash \
  --flash-mode keep --flash-freq keep --flash-size 16MB \
  0x0 "$BOOT" 0x8000 "$PARTS" 0x10000 "$APP"
