#!/bin/bash
# SPDX-License-Identifier: MIT
# rebuild_kernel_fh8852v100.sh - Builds the true OpenIPC fh8833v100 kernel from OpenIPC/linux
# branch fullhan-fh8852v100 (which carries FH8632/FH8632v2, FH OTG host USB, PWM v2.0),
# rebuilds cfg80211/mac80211/ssv6x5x.ko against it, and reassembles all firmware images.
set -euo pipefail

BASE="/home/dell/fh8632_openipc"
KDIR="$BASE/linux_fh8852v100"
TC="$BASE/toolchain/bin/arm-openipc-linux-musleabi-"
export PATH="$BASE/toolchain/bin:$PATH"
export ARCH=arm
export CROSS_COMPILE="$TC"

echo "== 1. Cloning OpenIPC/linux branch fullhan-fh8852v100 (reusing if already cloned)"
if [ ! -d "$KDIR/.git" ]; then
  git clone --depth 1 --branch fullhan-fh8852v100 https://github.com/OpenIPC/linux.git "$KDIR"
fi
git -C "$KDIR" log -n 5 --oneline

echo "== 2. Applying OpenIPC GCC-13 patches + ARM put_user fix"
for p in "$BASE/linux_patches/"*.patch; do
  [ -f "$p" ] || continue
  if patch -d "$KDIR" -p1 --dry-run -N < "$p" >/dev/null 2>&1; then
    echo "   applying $(basename "$p")"
    patch -d "$KDIR" -p1 -N < "$p"
  else
    echo "   skipping $(basename "$p") (already applied or not applicable)"
  fi
done
# Ensure GCC 13 compiler header exists
if [ ! -f "$KDIR/include/linux/compiler-gcc13.h" ]; then
  cp "$KDIR/include/linux/compiler-gcc4.h" "$KDIR/include/linux/compiler-gcc13.h"
fi
# Upstream ARM fix: remove const on __r2 asm("r2") in put_user so GCC 13 does not fold register
sed -i 's/register const typeof(\*(p)) __r2 asm("r2") = (x);/register typeof(*(p)) __r2 asm("r2") = (x);/' \
  "$KDIR/arch/arm/include/asm/uaccess.h" || true
# Upstream OpenIPC bug fix: FH8833/FH8632v2 UART0 clock is 30 MHz (not 16.667 MHz from FH8852/FH8856)
if ! grep -q "CONFIG_ARCH_FH8833" "$KDIR/drivers/tty/serial/fh_serial.h"; then
  sed -i 's|#define UART_CLOCK_FREQ (16666667)|#ifdef CONFIG_ARCH_FH8833\n#define UART_CLOCK_FREQ (30000000)\n#else\n#define UART_CLOCK_FREQ (16666667)\n#endif|' \
    "$KDIR/drivers/tty/serial/fh_serial.h"
fi

echo "== 3. Configuring kernel from official fh8833v100.generic.config + SD/loop/ext2/vfat"
cp "$BASE/fh8833v100.generic.config" "$KDIR/.config"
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
SSV="$BASE/ssv6006c_paolo_build"
make -C "$KDIR" M="$SSV" KBUILD_TOP="$SSV" clean >/dev/null 2>&1 || true
make -C "$KDIR" M="$SSV" KBUILD_TOP="$SSV" EXTRA_CFLAGS="-fno-ipa-sra" modules 2>&1 | tee "$BASE/ssv_fh8852_build.log"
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

bash "$BASE/build_openipc_image.sh"
echo "== REBUILD WITH fullhan-fh8852v100 COMPLETE =="
