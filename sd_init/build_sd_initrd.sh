#!/bin/bash
# SPDX-License-Identifier: MIT
# build_sd_initrd.sh - Builds tiny ARMv6KZ static sd_init -> initrd.fh8833v100 (U-Boot Legacy RAMDisk)
# and an empty persistent 8 MiB ext2 overlay image (overlay.ext2) for zero-flash FAT32 microSD boot.
set -euo pipefail

Z="${Z:-$HOME/cctv-zig/bin/python}"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
SRC="${SRC:-$SCRIPT_DIR/sd_init.c}"
OUT="${OUT:-$REPO_ROOT/out}"
KIT="$OUT/sd_boot_kit"
READELF="${READELF:-$(command -v arm-openipc-linux-musleabi-readelf || command -v arm-linux-gnueabihf-readelf || command -v readelf || true)}"

[ -x "$Z" ] || { echo "ERROR: zig venv $Z missing"; exit 1; }
[ -n "$READELF" ] && [ -x "$READELF" ] || { echo "ERROR: readelf not found (install binutils)"; exit 1; }

mkdir -p "$HOME/.cache" "$OUT" "$KIT"
W=$(mktemp -d "$HOME/.cache/sd_initrd.XXXXXX")
trap 'rm -rf "$W"' EXIT

echo "== 1. Compiling ARMv6KZ soft-float static sd_init"
tr -d '\r' < "$SRC" > "$W/sd_init.c"
"$Z" -m ziglang cc -target arm-linux-musleabi -mcpu=arm1176jzf_s \
  -Os -static -s -Wall -Wextra -Werror "$W/sd_init.c" -o "$W/init"
file "$W/init" | grep -q "ARM.*statically linked"
attrs=$("$READELF" -A "$W/init")
if grep -q "VFP registers" <<< "$attrs"; then
  echo "FAIL: VFP ABI detected in sd_init!"; exit 1
fi
echo "   sd_init binary: $(stat -c %s "$W/init") bytes"

echo "== 2. Packing cpio.gz + U-Boot Legacy RAMDisk (initrd.fh8833v100)"
mkdir -p "$W/root" "$W/root/dev" "$W/root/proc" "$W/root/sys" "$W/root/sd" "$W/root/ro" "$W/root/rw" "$W/root/newroot"
install -m 755 "$W/init" "$W/root/init"
(cd "$W/root" && find . | sort | cpio -o -H newc --owner=0:0 --quiet | gzip -9 -n > "$W/initramfs.cpio.gz")
mkimage -A arm -O linux -T ramdisk -C gzip -n "openipc-fuss-sd-initrd" -d "$W/initramfs.cpio.gz" "$W/initrd.fh8833v100"
mkimage -l "$W/initrd.fh8833v100"

echo "== 3. Creating clean 8 MiB persistent overlay.ext2"
mkdir -p "$W/ovl_seed/mnt/persist/cctv"
truncate -s 8M "$W/overlay.ext2"
/sbin/mke2fs -q -t ext2 -L openipc-ovl -d "$W/ovl_seed" -F "$W/overlay.ext2"

cp "$W/initrd.fh8833v100" "$OUT/initrd.fh8833v100"
cp "$W/initrd.fh8833v100" "$KIT/initrd.fh8833v100"
cp "$W/overlay.ext2" "$OUT/overlay.ext2"
cp "$W/overlay.ext2" "$KIT/overlay.ext2"

echo "   initrd.fh8833v100: $(stat -c %s "$OUT/initrd.fh8833v100") bytes"
echo "   overlay.ext2:      $(stat -c %s "$OUT/overlay.ext2") bytes"
echo "== SD INITRD BUILD COMPLETE =="
