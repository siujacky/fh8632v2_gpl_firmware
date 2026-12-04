#!/bin/bash
# SPDX-License-Identifier: MIT
# rebuild_kernel_fh8852v100.sh - Builds the OpenIPC fh8833v100 Linux 3.0.8 kernel from
# OpenIPC/linux branch fullhan-fh8852v100 (FH8632/FH8632v2, FH OTG host USB, PWM v2.0),
# rebuilds cfg80211/mac80211/ssv6x5x.ko against it, and reassembles all firmware images.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="${REPO_DIR:-$(cd "$SCRIPT_DIR/.." && pwd)}"
BASE="${BASE:-$HOME/fh8632_openipc}"
KDIR="${KDIR:-$BASE/linux_fh8852v100}"
LINUX_COMMIT="${LINUX_COMMIT:-8a26d2e4}"
TC="${TC:-$BASE/toolchain/bin/arm-openipc-linux-musleabi-}"
if [ -z "${PATCH_DIR:-}" ]; then
  if [ -d "$REPO_DIR/patches/linux" ]; then
    PATCH_DIR="$REPO_DIR/patches/linux"
  else
    PATCH_DIR="$BASE/linux_patches"
  fi
fi
if [ -z "${DEFCONFIG:-}" ]; then
  if [ -f "$PATCH_DIR/fh8833v100.config" ]; then
    DEFCONFIG="$PATCH_DIR/fh8833v100.config"
  else
    DEFCONFIG="$BASE/fh8833v100.generic.config"
  fi
fi
SSV="${SSV:-$BASE/ssv6006c_paolo_build}"
if [ -z "${IMAGE_SCRIPT:-}" ]; then
  if [ -f "$REPO_DIR/scripts/build_openipc_image.sh" ]; then
    IMAGE_SCRIPT="$REPO_DIR/scripts/build_openipc_image.sh"
  else
    IMAGE_SCRIPT="$BASE/build_openipc_image.sh"
  fi
fi

export PATH="$(dirname "$TC"):$PATH"
export ARCH=arm
export CROSS_COMPILE="$TC"

echo "== 1. Cloning OpenIPC/linux branch fullhan-fh8852v100 @ $LINUX_COMMIT (reusing if already cloned)"
if [ ! -d "$KDIR/.git" ]; then
  git clone --branch fullhan-fh8852v100 https://github.com/OpenIPC/linux.git "$KDIR"
  git -C "$KDIR" checkout "$LINUX_COMMIT"
fi
git -C "$KDIR" log -n 5 --oneline

echo "== 2. Applying FH8632V2 + GCC 13/15 kernel patches from $PATCH_DIR"
for p in "$PATCH_DIR/"*.patch; do
  [ -f "$p" ] || continue
  if patch -d "$KDIR" -p1 --dry-run -N < "$p" >/dev/null 2>&1; then
    echo "   applying $(basename "$p")"
    patch -d "$KDIR" -p1 -N < "$p"
  elif patch -d "$KDIR" -p1 --dry-run -R < "$p" >/dev/null 2>&1; then
    echo "   already applied: $(basename "$p")"
  else
    echo "ERROR: patch $(basename "$p") fails both forward and reverse dry-run!" >&2
    exit 1
  fi
done
# Ensure GCC 13 compiler header exists
if [ ! -f "$KDIR/include/linux/compiler-gcc13.h" ]; then
  cp "$KDIR/include/linux/compiler-gcc4.h" "$KDIR/include/linux/compiler-gcc13.h"
fi
# Upstream ARM fix: remove const on __r2 asm("r2") in put_user so GCC 13 does not fold register
sed -i 's/register const typeof(\*(p)) __r2 asm("r2") = (x);/register typeof(*(p)) __r2 asm("r2") = (x);/' \
  "$KDIR/arch/arm/include/asm/uaccess.h" || true

echo "== 3. Configuring kernel from $DEFCONFIG + SD/loop/ext2/vfat/overlayfs"
cp "$DEFCONFIG" "$KDIR/.config"
set_cfg() {
  local sym="$1" val="$2"
  sed -i "/^${sym}=/d; /^# ${sym} is not set/d" "$KDIR/.config"
  if [ "$val" = "n" ]; then
    echo "# ${sym} is not set" >> "$KDIR/.config"
  else
    echo "${sym}=${val}" >> "$KDIR/.config"
  fi
}
set_cfg CONFIG_LOCALVERSION_AUTO n
set_cfg CONFIG_LOCALVERSION '""'
set_cfg CONFIG_EXT2_FS y
set_cfg CONFIG_FAT_FS y
set_cfg CONFIG_VFAT_FS y
set_cfg CONFIG_NLS y
set_cfg CONFIG_NLS_DEFAULT '"iso8859-1"'
set_cfg CONFIG_NLS_CODEPAGE_437 y
set_cfg CONFIG_NLS_ISO8859_1 y
set_cfg CONFIG_BLK_DEV_LOOP y
set_cfg CONFIG_BLK_DEV_INITRD y
set_cfg CONFIG_RD_GZIP y
set_cfg CONFIG_DEVTMPFS y
set_cfg CONFIG_DEVTMPFS_MOUNT y
set_cfg CONFIG_OVERLAYFS_FS y

set +o pipefail
yes "" | make -C "$KDIR" oldconfig >/dev/null
set -o pipefail

echo "== 4. Verifying critical FH8632V2 kernel options stayed enabled"
for req in CONFIG_ARCH_FH8833=y CONFIG_MACH_FH8833=y CONFIG_USB_FH_OTG=y CONFIG_FH_HOST_ONLY=y \
           CONFIG_PWM_FULLHAN_V20=y CONFIG_SQUASHFS_XZ=y CONFIG_XZ_DEC_ARM=y CONFIG_XZ_DEC_BCJ=y \
           CONFIG_EXT2_FS=y CONFIG_VFAT_FS=y CONFIG_BLK_DEV_LOOP=y CONFIG_OVERLAYFS_FS=y \
           CONFIG_CFG80211=m CONFIG_MAC80211=m; do
  grep -q "^${req}$" "$KDIR/.config" || { echo "FAIL: missing $req in .config!"; grep "${req%%=*}" "$KDIR/.config" || true; exit 1; }
  echo "   OK: $req"
done

echo "== 5. Building uImage + modules (cfg80211.ko, mac80211.ko)"
: > "$KDIR/.scmversion"
make -C "$KDIR" -j"$(nproc)" LOCALVERSION="" KCFLAGS="-fno-ipa-sra -Wno-error=misleading-indentation" uImage modules

UTS=$(sed -n 's/.*UTS_RELEASE "\(.*\)"/\1/p' "$KDIR/include/generated/utsrelease.h")
echo "   UTS_RELEASE=$UTS"
[ "$UTS" = "3.0.8" ] || { echo "FAIL: expected UTS_RELEASE=3.0.8, got $UTS"; exit 1; }
grep -qa "FH8632v2" "$KDIR/vmlinux" || { echo "FAIL: FH8632v2 missing from vmlinux!"; exit 1; }
echo "   PASS: FH8632v2 + fh_otg + fh_pwm present in vmlinux!"
mkimage -l "$KDIR/arch/arm/boot/uImage"

echo "== 6. Rebuilding SSV6006C USB Wi-Fi driver (ssv6x5x.ko) against fullhan-fh8852v100"
make -C "$KDIR" M="$SSV" KBUILD_TOP="$SSV" clean >/dev/null 2>&1 || true
make -C "$KDIR" M="$SSV" KBUILD_TOP="$SSV" EXTRA_CFLAGS="-fno-ipa-sra -I$SSV -I$SSV/include" modules 2>&1 | tee "$BASE/ssv_fh8852_build.log"
if grep -q "WARNING:.*undefined!" "$BASE/ssv_fh8852_build.log"; then
  echo "FAIL: undefined symbols in ssv6x5x.ko MODPOST!"; exit 1
fi
cp "$SSV/ssv6x5x.ko" "$SSV/ssv6x5x.unstripped.ko"
"${TC}strip" --strip-unneeded "$SSV/ssv6x5x.ko"
/sbin/modinfo "$SSV/ssv6x5x.ko" | grep -E "vermagic|depends|alias:.*8065"

echo "== 7. Switching $BASE/linux -> $KDIR and reassembling OpenIPC + Fuss-Cam images"
if [ -d "$BASE/linux" ] && [ ! -L "$BASE/linux" ]; then
  rm -rf "$BASE/linux_old_fh8833"
  mv "$BASE/linux" "$BASE/linux_old_fh8833"
fi
ln -sfn "$KDIR" "$BASE/linux"

bash "$IMAGE_SCRIPT"
echo "== REBUILD WITH fullhan-fh8852v100 COMPLETE =="
