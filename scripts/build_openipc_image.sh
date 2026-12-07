#!/bin/bash
# SPDX-License-Identifier: MIT
# build_openipc_image.sh - Reproducible OpenIPC fh8833v100 + Fuss-Cam v1.0.3 firmware image builder
# for Xiaoyi Fullhan FH8632V2 (MIS2008 MIPI + SSV6006C USB Wi-Fi + Pan PWM1/2/4/5 + Tilt GPIO46/41/34/17).
#
# Outputs (under $OUT_DIR):
#   uImage.fh8833v100                        OpenIPC Linux 3.0.8 kernel (<= 2,048 KiB mtd3 budget)
#   rootfs.openipc-fuss-fh8632v2.squashfs    Reproducible XZ SquashFS rootfs (<= 4,096 KiB mtd4 budget)
#   rootfs.openipc-fuss-fh8632v2.ext2        Zero-flash-risk ext2 rootfs image for microSD partition 2
#   sd_boot_kit/                             Zero-flash U-Boot microSD bring-up kit + SHA256SUMS.txt
set -euo pipefail

BASE_ROOTFS="${BASE_ROOTFS:-$HOME/openipc_test/rootfs_ext}"
LINUX_DIR="${LINUX_DIR:-$HOME/fh8632_openipc/linux}"
SSV_DIR="${SSV_DIR:-$HOME/fh8632_openipc/ssv6006c_paolo_build}"
STOCK_EXT="${STOCK_EXT:-$HOME/fh8632v2_ext}"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [ -d "$SCRIPT_DIR/firmware" ]; then REPO_ROOT="$SCRIPT_DIR"; else REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"; fi
WIN_ROOT="${WIN_ROOT:-$REPO_ROOT}"
if [ -z "${FUSS_REPO:-}" ]; then
  if [ -d "$HOME/cctv-1-fuss-cam/webapp/on_camera" ]; then FUSS_REPO="$HOME/cctv-1-fuss-cam"
  else FUSS_REPO="/mnt/c/cctv-1-fuss-cam"; fi
fi
OVERLAY="${OVERLAY:-$WIN_ROOT/rootfs_overlay}"
BIN_DIR="${BIN_DIR:-$WIN_ROOT/out/bin}"
OUT_DIR="${OUT_DIR:-$WIN_ROOT/out}"
WORK="${WORK:-$HOME/fh8632_openipc/image_work}"
STRIP="${STRIP:-$HOME/fh8632_openipc/toolchain/bin/arm-openipc-linux-musleabi-strip}"

require_grep() {
  local pat="$1" file="$2" label="$3"
  grep -qE -- "$pat" "$file" || { echo "ERROR: expected edit [$label] did not take effect in $file"; exit 1; }
}

MAX_KERNEL=$((2048 * 1024))   # mtd3 = 0x200000 = 2,097,152 bytes
MAX_ROOTFS=$((4096 * 1024))   # mtd4 = 0x400000 = 4,194,304 bytes
MKFS_TIME=1795824000

echo "== 1. Verifying all prerequisite build artifacts"
for f in \
  "$LINUX_DIR/arch/arm/boot/uImage" \
  "$LINUX_DIR/net/wireless/cfg80211.ko" \
  "$LINUX_DIR/net/mac80211/mac80211.ko" \
  "$SSV_DIR/ssv6x5x.ko" \
  "$SSV_DIR/image/ssv6x5x-sw.bin" \
  "$STOCK_EXT/home/base/firmware/ssv6x5x/ssv6x5x-wifi.cfg" \
  "$WIN_ROOT/firmware/rtthread_arc_FH8632.bin" \
  "$WIN_ROOT/firmware/isp_fh8632v1.ko" \
  "$WIN_ROOT/isp_fh8632v1/libisp.so" \
  "$WIN_ROOT/isp_fh8632v1/libispcore.so" \
  "$WIN_ROOT/isp_fh8632v1/libmipi.so" \
  "$WIN_ROOT/sensor_mis2008/libmis2008_mipi.so" \
  "$BIN_DIR/onvifd" "$BIN_DIR/cctv-mediad" "$BIN_DIR/cctv-tlsd" \
  "$BIN_DIR/cctv-fusslink" "$BIN_DIR/fh8632-ctl" "$BIN_DIR/cctv-wpa" "$BIN_DIR/wpa_supplicant" \
  "$FUSS_REPO/webapp/on_camera/openapi.json" \
  "$FUSS_REPO/webapp/on_camera/docs_v010.html" \
  "$FUSS_REPO/sdimage/overlay/etc/init.d/S99network" \
  "$FUSS_REPO/sdimage/overlay/etc/udhcpc-lan.script"; do
  [ -f "$f" ] || { echo "ERROR: missing required file: $f"; exit 1; }
done

KERNEL_SZ=$(stat -c %s "$LINUX_DIR/arch/arm/boot/uImage")
[ "$KERNEL_SZ" -le "$MAX_KERNEL" ] || { echo "ERROR: uImage ($KERNEL_SZ) exceeds $MAX_KERNEL"; exit 1; }
echo "   uImage.fh8833v100: $KERNEL_SZ bytes ($(( (MAX_KERNEL - KERNEL_SZ) / 1024 )) KiB free in mtd3)"

rm -rf "$WORK"
mkdir -p "$WORK" "$OUT_DIR/sd_boot_kit"

assemble_rootfs() {
  local R="$1"
  rm -rf "$R"
  cp -a "$BASE_ROOTFS" "$R"

  # 1. Strip OpenIPC bloat & conflicting/unneeded services
  rm -rf \
    "$R/var/www" \
    "$R/lib/firmware/mediatek" \
    "$R/lib/firmware/mt7601u.bin" \
    "$R/lib/firmware/rtthread_arc_FH8852.bin" \
    "$R/lib/firmware/rtthread_arc_FH8852_human_detect.bin" \
    "$R/lib/firmware/rtthread_arc_FH8856.bin" \
    "$R/lib/firmware/rtthread_arc_FH8856_human_detect.bin" \
    "$R/lib/modules/3.0.8/fullhan/hevc.ko" \
    "$R/lib/modules/3.0.8/fullhan/media_process_no_sc.ko" \
    "$R/lib/modules/3.0.8/kernel/drivers/net/wireless" \
    "$R/lib/modules/3.0.8/kernel/drivers/net/tun.ko" \
    "$R/lib/modules/3.0.8/kernel/drivers/misc/eeprom" \
    "$R/lib/modules/3.0.8/kernel/fs/fat" \
    "$R/etc/init.d/S40network" \
    "$R/etc/init.d/S49ntpd" \
    "$R/etc/init.d/S60crond" \
    "$R/etc/init.d/S98vtun" \
    "$R/usr/bin/curl" "$R/usr/bin/haserl" \
    "$R/usr/bin/camhi-motor" "$R/usr/bin/i2c-motor" "$R/usr/bin/ingenic-motor" "$R/usr/bin/ntfy.sh" \
    "$R/usr/sbin/vtund" "$R/usr/sbin/crashlog-send" "$R/usr/sbin/openipc-claim" \
    "$R/usr/sbin/telegram" "$R/usr/sbin/tunnel" "$R/usr/sbin/updatewebui" "$R/usr/sbin/fw-autoupdate" \
    "$R/usr/sbin/sysupgrade" "$R/usr/sbin/wpa_cli" "$R/usr/sbin/wpa_passphrase" \
    "$R/usr/lib/libcurl.so"* "$R/usr/lib/libaudio_codec.so"

  # Install clean-room FH8632V2 ISP v1 libraries (replacing OpenIPC ISP v2 blobs)
  # and keep ONLY our clean-room libmipi.so + native libmis2008_mipi.so in /usr/lib/sensors
  install -m 755 "$WIN_ROOT/isp_fh8632v1/libisp.so" "$R/usr/lib/libisp.so"
  install -m 755 "$WIN_ROOT/isp_fh8632v1/libispcore.so" "$R/usr/lib/libispcore.so"
  install -m 755 "$WIN_ROOT/isp_fh8632v1/libmipi.so" "$R/usr/lib/libmipi.so"
  find "$R/usr/lib/sensors" -type f -delete
  install -m 755 "$WIN_ROOT/isp_fh8632v1/libmipi.so" "$R/usr/lib/sensors/libmipi.so"
  install -m 755 "$WIN_ROOT/sensor_mis2008/libmis2008_mipi.so" "$R/usr/lib/sensors/libmis2008_mipi.so"
  ln -sf libmis2008_mipi.so "$R/usr/lib/sensors/libMIS2008_mipi.so"

  # Keep ONLY mis2008 tuning (derived from OpenIPC mis2006 2640-byte ABI) + stock 2292-byte backup for A/B testing
  mkdir -p "$WORK/mis_tmp"
  cp "$R/etc/sensors/mis2006_mipi_attr.hex" "$WORK/mis_tmp/mis2008_mipi_attr.hex"
  cp "$R/etc/sensors/mis2006_mipi_night_attr.hex" "$WORK/mis_tmp/mis2008_mipi_night_attr.hex"
  cp "$R/etc/sensors/mis2006_mipi_whitelight_attr.hex" "$WORK/mis_tmp/mis2008_mipi_whitelight_attr.hex"
  rm -rf "$R/etc/sensors"
  mkdir -p "$R/etc/sensors/stock_2292"
  install -m 644 "$WORK/mis_tmp/"*.hex "$R/etc/sensors/"
  [ -f "$STOCK_EXT/backup/isp/sensor_isp_attr.hex" ] && install -m 644 "$STOCK_EXT/backup/isp/sensor_isp_attr.hex" "$R/etc/sensors/stock_2292/"
  [ -f "$STOCK_EXT/backup/isp/sensor_isp_night_attr.hex" ] && install -m 644 "$STOCK_EXT/backup/isp/sensor_isp_night_attr.hex" "$R/etc/sensors/stock_2292/"

  # 2. Install kernel Wi-Fi stack (cfg80211 + mac80211 + SSV6006C USB 8065:6000) & firmware
  mkdir -p "$R/lib/modules/3.0.8/kernel/net/wireless" \
           "$R/lib/modules/3.0.8/kernel/net/mac80211" \
           "$R/lib/modules/3.0.8/extra" \
           "$R/lib/firmware"
  install -m 644 "$LINUX_DIR/net/wireless/cfg80211.ko" "$R/lib/modules/3.0.8/kernel/net/wireless/cfg80211.ko"
  install -m 644 "$LINUX_DIR/net/mac80211/mac80211.ko" "$R/lib/modules/3.0.8/kernel/net/mac80211/mac80211.ko"
  install -m 644 "$SSV_DIR/ssv6x5x.ko" "$R/lib/modules/3.0.8/extra/ssv6x5x.ko"
  # Strip debug symbols from cfg80211/mac80211 for flash savings while preserving relocation symbols
  "$STRIP" --strip-unneeded \
    "$R/lib/modules/3.0.8/kernel/net/wireless/cfg80211.ko" \
    "$R/lib/modules/3.0.8/kernel/net/mac80211/mac80211.ko"

  install -m 644 "$SSV_DIR/image/ssv6x5x-sw.bin" "$R/lib/firmware/ssv6x5x-sw.bin"
  install -m 644 "$WIN_ROOT/firmware/rtthread_arc_FH8632.bin" "$R/lib/firmware/rtthread_arc_FH8632.bin"
  # Strip 5 Xiaoyi-vendor-only ssv6x5x-wifi.cfg keys unsupported by open ssv6x5x.ko (eliminates WARN_ON trace)
  tr -d '\r' < "$STOCK_EXT/home/base/firmware/ssv6x5x/ssv6x5x-wifi.cfg" \
    | grep -vE '^(fw_reset|fw_tx_waitnum|fw_tx_duration|fw_tx_duration_period|hci_trigger_qlen)[[:space:]]*=' \
    > "$R/lib/firmware/ssv6x5x-wifi.cfg"
  chmod 644 "$R/lib/firmware/ssv6x5x-wifi.cfg"

  # Install Fullhan FH8632_IPC_V1.1 ISP v1 kernel module (matches FH8632V2 ISPP/ISPF hardware
  # at 0xE8400000/0xE8500000; OpenIPC ships ISP v2 isp.ko which uses 0xEA000000!)
  install -m 644 "$WIN_ROOT/firmware/isp_fh8632v1.ko" "$R/lib/modules/3.0.8/fullhan/isp.ko"

  # Fix upstream OpenIPC fh8833v100 bug #2: OpenIPC ships FH8856 rtvbus.ko whose ARM<->ARC PMU IRQ
  # register offsets (0x1e4/0x1f0/0x1f4) are swapped relative to FH8833/FH8632v2 (0x1f0/0x1e4/0x1e8).
  # Patch those 3 exact ARM MOV-immediate instructions deterministically with strict pre/post checks.
  python3 - "$R/lib/modules/3.0.8/fullhan/rtvbus.ko" <<'PYEOF'
import sys, struct

# rtvbus.ko: FH8833 PMU IRQ registers (0x1e4/0x1f0/0x1e8)
ko = sys.argv[1]
data = bytearray(open(ko, "rb").read())
patches = [
    ("rt_vmm_clear_emuint (0x1f0->0x1e4)",   0x68,   0xe3a00e1f, 0xe3a00f79),
    ("rt_vmm_trigger_emuint (0x1e4->0x1f0)", 0x84,   0xe3a00f79, 0xe3a00e1f),
    ("_vbus_isr2 (0x1f4->0x1e8)",            0x1210, 0xe3a00f7d, 0xe3a00f7a),
]
for name, off, old, new in patches:
    cur = struct.unpack_from("<I", data, off)[0]
    if cur != old:
        raise SystemExit(f"ERROR: rtvbus.ko {name} at {hex(off)} has {hex(cur)}, expected {hex(old)}")
    struct.pack_into("<I", data, off, new)
open(ko, "wb").write(data)
PYEOF

  # Regenerate modules.dep for BusyBox modprobe
  /sbin/depmod -b "$R" 3.0.8 || {
    echo "ERROR: depmod failed"; exit 1;
  }

  # 3. Install Fuss-Cam ARMv6KZ static daemons, AP-capable wpa_supplicant 2.12, & offline Swagger API docs
  for b in onvifd cctv-mediad cctv-tlsd cctv-fusslink fh8632-ctl cctv-wpa wpa_supplicant; do
    install -m 755 "$BIN_DIR/$b" "$R/usr/sbin/$b"
  done
  mkdir -p "$R/usr/share/cctv" "$R/mnt/persist/cctv" "$R/run/fusslink"
  tr -d '\r' < "$FUSS_REPO/webapp/on_camera/openapi.json" > "$R/usr/share/cctv/openapi.json"
  tr -d '\r' < "$FUSS_REPO/webapp/on_camera/docs_v010.html" > "$R/usr/share/cctv/docs.html"
  chmod 644 "$R/usr/share/cctv/openapi.json" "$R/usr/share/cctv/docs.html"

  # 4. Install Fuss-Cam S99network + udhcpc-lan.script
  #    - Replace sleep 12 vendor delay with smart wlan0 wait
  #    - Perform clean wlan0 down/up VIF reset around SSV6006C AP <-> STA mode switches
  tr -d '\r' < "$FUSS_REPO/sdimage/overlay/etc/init.d/S99network" > "$R/etc/init.d/S99network"
  sed -i 's|  sleep 12   # let the vendor app finish probing wlan0 at start-up|  w=0; while [ $w -lt 20 ] \&\& [ ! -d /sys/class/net/$IF ]; do sleep 1; w=$((w + 1)); done|' "$R/etc/init.d/S99network"
  sed -i 's|  ifconfig $IF 0.0.0.0 up|  ifconfig $IF down 2>/dev/null; sleep 1; ifconfig $IF 0.0.0.0 up; sleep 1|' "$R/etc/init.d/S99network"
  sed -i 's|  ifconfig $IF 0.0.0.0 2>/dev/null|  ifconfig $IF down 2>/dev/null; sleep 1; ifconfig $IF 0.0.0.0 up 2>/dev/null; sleep 1|' "$R/etc/init.d/S99network"
  sed -i 's|ctrl_interface=/var/run/wpa_supplicant\\nnetwork={|ctrl_interface=/var/run/wpa_supplicant\\nap_scan=2\\nnetwork={|' "$R/etc/init.d/S99network"
  sed -i "s|grep -v '\^ctrl_interface='|grep -vE '^(ctrl_interface\|update_config)='|" "$R/etc/init.d/S99network"
  require_grep 'while \[ \$w -lt 20 \]' "$R/etc/init.d/S99network" "S99network smart wlan0 wait"
  require_grep 'ifconfig \$IF down 2>/dev/null; sleep 1; ifconfig \$IF 0\.0\.0\.0 up; sleep 1' "$R/etc/init.d/S99network" "S99network AP->STA reset"
  require_grep 'ap_scan=2' "$R/etc/init.d/S99network" "S99network ap_scan=2"
  require_grep 'update_config' "$R/etc/init.d/S99network" "S99network strip update_config"
  chmod 755 "$R/etc/init.d/S99network"
  tr -d '\r' < "$FUSS_REPO/sdimage/overlay/etc/udhcpc-lan.script" > "$R/etc/udhcpc-lan.script"
  chmod 755 "$R/etc/udhcpc-lan.script"

  # 5. Install OpenIPC + FH8632V2 custom overlay scripts and configs (LF normalized)
  tr -d '\r' < "$OVERLAY/usr/bin/load_fullhan" > "$R/usr/bin/load_fullhan"; chmod 755 "$R/usr/bin/load_fullhan"
  tr -d '\r' < "$OVERLAY/usr/sbin/cctv-factory-reset" > "$R/usr/sbin/cctv-factory-reset"; chmod 755 "$R/usr/sbin/cctv-factory-reset"
  tr -d '\r' < "$OVERLAY/etc/majestic.yaml" > "$R/etc/majestic.yaml"; chmod 644 "$R/etc/majestic.yaml"
  tr -d '\r' < "$OVERLAY/etc/modules" > "$R/etc/modules"; chmod 644 "$R/etc/modules"
  tr -d '\r' < "$OVERLAY/etc/sysctl.conf" > "$R/etc/sysctl.conf"; chmod 644 "$R/etc/sysctl.conf"
  for s in S34fh8632_hw S35modules S99onvifd S99mediad S99tlsd S99fusslink; do
    tr -d '\r' < "$OVERLAY/etc/init.d/$s" > "$R/etc/init.d/$s"
    chmod 755 "$R/etc/init.d/$s"
  done

  # Configure S95majestic to export SENSOR=mis2008_mipi, honor nomedia rescue flag,
  # and write /run/majestic.pid when running
  sed -i '2a export SENSOR=mis2008_mipi\ngrep -qw nomedia /proc/cmdline 2>/dev/null && exit 0' "$R/etc/init.d/S95majestic"
  sed -i 's|start-stop-daemon -S -q -x "$DAEMON_PATH" -a "$DAEMON" -- $DAEMON_ARGS|start-stop-daemon -S -q -m -p /run/majestic.pid -x "$DAEMON_PATH" -a "$DAEMON" -- $DAEMON_ARGS|' "$R/etc/init.d/S95majestic"
  require_grep '^export SENSOR=mis2008_mipi$' "$R/etc/init.d/S95majestic" "S95majestic SENSOR export"
  require_grep '-m -p /run/majestic\.pid' "$R/etc/init.d/S95majestic" "S95majestic pidfile"

  # Fix root login shell (OpenIPC base sets /usr/sbin/openipc-claim which we stripped)
  sed -i 's|^root:x:0:0:root:/root:/usr/sbin/openipc-claim$|root:x:0:0:root:/root:/bin/sh|' "$R/etc/passwd"
  require_grep '^root:x:0:0:root:/root:/bin/sh$' "$R/etc/passwd" "root login shell"
  # Ensure nobody (65534) exists in rootfs /etc/passwd and /etc/group
  grep -q '^nobody:' "$R/etc/passwd" || echo 'nobody:x:65534:65534:nobody:/:/bin/false' >> "$R/etc/passwd"
  grep -q '^nobody:' "$R/etc/group"  || echo 'nobody:x:65534:' >> "$R/etc/group"

  # Stamp version banners
  printf 'openipc-fh8632v2-fuss v1.0.3 (OpenIPC fh8833v100 Linux 3.0.8 + MIS2008 + SSV6006C + Fuss-Cam v0.10-fuss; 0 Xiaoyi binaries)\n' \
    > "$R/etc/sd-image-version"
  printf 'openipc-fh8632v2-v1.0.3-fuss\n' > "$R/etc/fuss-fw-ver"
  chmod 644 "$R/etc/sd-image-version" "$R/etc/fuss-fw-ver"

  # Harden permissions (no world-writable dirs except /tmp, /var/tmp; zero setuid/setgid)
  find "$R" -type d ! -path "$R/tmp" ! -path "$R/var/tmp" -perm /022 -exec chmod go-w {} +
  [ -z "$(find "$R" -perm /6000 -type f)" ] || { echo "ERROR: setuid/setgid binary found!"; exit 1; }
}

echo "== 2. Assembling reproducible OpenIPC + Fuss-Cam rootfs (twice, byte-compared)"
assemble_rootfs "$WORK/r1"
assemble_rootfs "$WORK/r2"

echo "== 3. Running inline rootfs integrity & script lint checks"
R="$WORK/r1"
# Every .ko must match kernel vermagic 3.0.8 mod_unload ARMv6
KO_CNT=0
while IFS= read -r -d '' ko; do
  vm=$(/sbin/modinfo -F vermagic "$ko" | tr -d ' \n')
  if [ "$vm" != "3.0.8mod_unloadARMv6" ]; then
    echo "ERROR: vermagic mismatch on $ko: [$vm]"; exit 1
  fi
  KO_CNT=$((KO_CNT + 1))
done < <(find "$R/lib/modules/3.0.8" -name '*.ko' -print0 | sort -z)
echo "   PASS: all $KO_CNT kernel modules match vermagic '3.0.8 mod_unload ARMv6'"

# Every init script and helper script must pass OpenIPC BusyBox ash -n and contain 0 CR bytes
for shf in "$R/etc/init.d/"S* "$R/etc/udhcpc-lan.script" "$R/usr/bin/load_fullhan" "$R/usr/sbin/cctv-factory-reset" "$R/init"; do
  [ -f "$shf" ] || continue
  if grep -q $'\r' "$shf"; then echo "ERROR: CRLF in $shf"; exit 1; fi
  qemu-arm-static -L "$R" "$R/bin/busybox" sh -n "$shf" || { echo "ERROR: ash syntax error in $shf"; exit 1; }
done
echo "   PASS: all init scripts + load_fullhan + /init pass OpenIPC BusyBox sh -n (0 CRLF)"

# Zero Xiaoyi vendor cloud/P2P binaries anywhere in rootfs
if find "$R" \( -iname '*p2p_tnp*' -o -iname '*xiaoyi*' -o -iname '*yitechnology*' \
  -o -name 'rmm' -o -name 'cloud' -o -name 'mp4record' -o -name 'dispatch' \
  -o -name 'watch_process' -o -name 'ipc_multicast' -o -name 'oss' \
  -o -name 'fserver' -o -name 'tserver' -o -name 'inetd' \) | grep -q .; then
  echo "ERROR: Xiaoyi vendor artifact found in OpenIPC rootfs!"; exit 1
fi
echo "   PASS: zero Xiaoyi vendor binaries present in rootfs"

# Verify root login shell exists and is executable
ROOT_SH=$(awk -F: '$1=="root"{print $7}' "$R/etc/passwd")
[ -n "$ROOT_SH" ] && [ -x "$R$ROOT_SH" ] || { echo "ERROR: invalid root shell in /etc/passwd: [$ROOT_SH]"; exit 1; }
echo "   PASS: root login shell verified ($ROOT_SH)"

# Verify depmod resolved ssv6x5x -> mac80211 -> cfg80211
grep -q "extra/ssv6x5x.ko:.*mac80211.ko.*cfg80211.ko" "$R/lib/modules/3.0.8/modules.dep" || {
  echo "ERROR: modules.dep missing ssv6x5x dependency chain!"; cat "$R/lib/modules/3.0.8/modules.dep"; exit 1;
}
echo "   PASS: modules.dep dependency chain verified for ssv6x5x.ko + fullhan osdrv"

# Verify AP-capable wpa_supplicant 2.12 and hardware watchdog symlink in S34fh8632_hw
WPA_VER_OUT=$(qemu-arm-static -L "$R" "$R/usr/sbin/wpa_supplicant" -v 2>&1 || true)
grep -q "wpa_supplicant v2.12" <<< "$WPA_VER_OUT" || {
  echo "ERROR: rootfs does not contain AP-capable wpa_supplicant v2.12! Got: $WPA_VER_OUT"; exit 1;
}
grep -q "ln -s /dev/watchdog /dev/watchdog0" "$R/etc/init.d/S34fh8632_hw" || {
  echo "ERROR: S34fh8632_hw missing /dev/watchdog -> /dev/watchdog0 symlink!"; exit 1;
}
echo "   PASS: AP-capable wpa_supplicant v2.12 + hardware watchdog symlink verified in rootfs"

echo "== 4. Building deterministic XZ+ARM-BCJ SquashFS (twice, byte-compared) + ext2 SD rootfs"
env -u SOURCE_DATE_EPOCH mksquashfs "$WORK/r1" "$WORK/rootfs1.sq" \
  -comp xz -Xbcj arm -b 128K -all-root -noappend -no-xattrs -quiet -no-progress \
  -mkfs-time "$MKFS_TIME" -all-time "$MKFS_TIME" > /dev/null
env -u SOURCE_DATE_EPOCH mksquashfs "$WORK/r2" "$WORK/rootfs2.sq" \
  -comp xz -Xbcj arm -b 128K -all-root -noappend -no-xattrs -quiet -no-progress \
  -mkfs-time "$MKFS_TIME" -all-time "$MKFS_TIME" > /dev/null
cmp "$WORK/rootfs1.sq" "$WORK/rootfs2.sq" || { echo "ERROR: SquashFS build is not reproducible!"; exit 1; }

ROOTFS_SZ=$(stat -c %s "$WORK/rootfs1.sq")
echo "   rootfs.openipc-fuss-fh8632v2.squashfs: $ROOTFS_SZ bytes ($((ROOTFS_SZ / 1024)) KiB / $((MAX_ROOTFS / 1024)) KiB mtd4 budget)"
if [ "$ROOTFS_SZ" -gt "$MAX_ROOTFS" ]; then
  echo "ERROR: SquashFS ($ROOTFS_SZ bytes) exceeds mtd4 limit ($MAX_ROOTFS bytes)! Top dirs:"
  du -sh "$WORK/r1"/* | sort -hr
  exit 1
fi
echo "   PASS: reproducible SquashFS fits in $((MAX_ROOTFS / 1024)) KiB mtd4 with $(( (MAX_ROOTFS - ROOTFS_SZ) / 1024 )) KiB free!"

# Build 24 MiB ext2 image for zero-flash microSD partition 2 boot (rw rootfs)
rm -f "$WORK/rootfs.ext2"
truncate -s 24M "$WORK/rootfs.ext2"
/sbin/mke2fs -q -t ext2 -L openipc-fuss -d "$WORK/r1" -F "$WORK/rootfs.ext2"

echo "== 5. Copying release artifacts & generating SHA256SUMS.txt"
cp "$LINUX_DIR/arch/arm/boot/uImage" "$OUT_DIR/uImage.fh8833v100"
cp "$WORK/rootfs1.sq" "$OUT_DIR/rootfs.openipc-fuss-fh8632v2.squashfs"
cp "$WORK/rootfs.ext2" "$OUT_DIR/rootfs.openipc-fuss-fh8632v2.ext2"
cp "$LINUX_DIR/arch/arm/boot/uImage" "$OUT_DIR/sd_boot_kit/uImage.fh8833v100"
cp "$WORK/rootfs1.sq" "$OUT_DIR/sd_boot_kit/rootfs.openipc-fuss-fh8632v2.squashfs"
cp "$WORK/rootfs.ext2" "$OUT_DIR/sd_boot_kit/rootfs.openipc-fuss-fh8632v2.ext2"

cat > "$OUT_DIR/sd_boot_kit/boot_uboot_commands.txt" <<'EOF'
# ==============================================================================
# Zero-Flash-Risk microSD Bring-Up for Xiaoyi FH8632V2 (OpenIPC + Fuss-Cam v1.0)
# ==============================================================================
# SAFETY: These commands boot 100% from microSD + RAM without modifying a single
# byte of SPI NOR flash (mtd0..mtd7). Power-cycling the camera boots stock flash.
#
# 1. Prepare a microSD card (2 partitions):
#    - Partition 1 (FAT32, e.g. 64 MiB): copy uImage.fh8833v100 to root of FAT32
#    - Partition 2 (ext2,  >= 32 MiB):   dd if=rootfs.openipc-fuss-fh8632v2.ext2 of=/dev/sdX2 bs=1M
#      (Optional pre-seeded Wi-Fi: mount p2 and create /mnt/persist/cctv/wpa.conf)
#
# 2. Connect UART0 @ 115200 8N1, power on camera, hold 'E' (stock Xiaoyi abort key) to enter U-Boot prompt.
#
# 3. Run these U-Boot commands (ZERO flash writes!):
mmcinfo
fatload mmc 0 0xA1000000 uImage.fh8833v100
setenv bootargs console=ttyS0,115200 mem=36M root=/dev/mmcblk0p2 rootfstype=ext2 rw rootwait init=/sbin/init mtdparts=spi_flash:64k(bootstrap),64k(uboot-env),256k(uboot),2048k(kernel),4096k(rootfs),1536k(rootfs_data),64k(mfc),64k(conf)
bootm 0xA1000000
#
#    (Alternative if 1080p ISP needs more VMM pool: change mem=36M to mem=32M or mem=29M;
#     /usr/bin/load_fullhan automatically computes a non-overlapping VMM pool!)
#
# 4. On-camera bring-up checks once booted to console:
#    - dmesg | grep -E "ssv|wlan0|mis2008|vmm|rtvbus|fh_wdt"
#    - ip addr show wlan0
#    - ps | grep -E "majestic|onvifd|cctv-"
#    - fh8632-ctl ptz pan 200 1500
#    - fh8632-ctl snap /tmp/test.jpg && ls -lh /tmp/test.jpg
#    - Open http://<camera-ip>/ and https://<camera-ip>/ and http://<camera-ip>/docs
#
# 5. PERMANENT FLASH:
#    Use one_fh8632.bin (built by tools/build_one_fh8632.py) on FAT32 microSD partition 1
#    for automatic stock U-Boot flashing of 0x000000..0x7DFFFF (mtd0..mtd5), leaving factory
#    mtd6 (mfc) and mtd7 (conf) at 0x7E0000..0x7FFFFF completely untouched.
#    Flash partition budgets: mtd3 kernel <= 2,048 KiB (0x200000), mtd4 rootfs <= 4,096 KiB (0x400000).
EOF

(cd "$OUT_DIR" && sha256sum uImage.fh8833v100 rootfs.openipc-fuss-fh8632v2.squashfs rootfs.openipc-fuss-fh8632v2.ext2 | tee SHA256SUMS.txt)
cp "$OUT_DIR/SHA256SUMS.txt" "$OUT_DIR/sd_boot_kit/SHA256SUMS.txt"

echo "== STEP 5 COMPLETE: OPENIPC + FUSS-CAM IMAGES ASSEMBLED =="
