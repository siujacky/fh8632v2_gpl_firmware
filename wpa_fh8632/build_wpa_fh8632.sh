#!/bin/bash
# SPDX-License-Identifier: MIT
# build_wpa_fh8632.sh - Cross-compile AP-capable wpa_supplicant 2.12 + libnl-tiny
# for FH8632V2 (ARM1176JZF-S ARMv6KZ, OpenIPC musl dynamic libc).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
TC="${TC:-$HOME/fh8632_openipc/toolchain/bin}"
CC="${CC:-$TC/arm-linux-gcc}"
AR="${AR:-$TC/arm-linux-ar}"
RANLIB="${RANLIB:-$TC/arm-linux-ranlib}"
STRIP="${STRIP:-$TC/arm-linux-strip}"
READELF="${READELF:-$TC/arm-linux-readelf}"
SYSROOT="${SYSROOT:-$HOME/fh8632_openipc/toolchain/arm-openipc-linux-musleabi/sysroot}"

WIN_DIR="${WIN_DIR:-$REPO_ROOT}"
CFG="${CFG:-$WIN_DIR/wpa_fh8632/wpa_supplicant.config}"
OUT="${OUT:-$WIN_DIR/out/bin/wpa_supplicant}"
WORK="${WORK:-$HOME/fh8632_openipc/wpa_build}"

WPA_VER="2.12"
WPA_SHA256="08e23937e16d0155e55cab2b51f51fbe10d80a1aa91c4e15442645059b737ef6"
NL_COMMIT="40493a655d8caa2ccf5206dde1e733abe2920432"
NL_TAR_SHA256="baf2ff249c335dc168961b500981a7aa88f53d7dafe26ee50d31b143721d2af1"

WPA_TB="${WPA_TB:-$WORK/dl/wpa_supplicant-${WPA_VER}.tar.gz}"
NL_TB="${NL_TB:-$WORK/dl/libnl-tiny-40493a655d8c.tar.gz}"

mkdir -p "$WORK/dl" "$WORK/src-nl" "$WORK/src-wpa" "$WORK/nl" "$(dirname "$OUT")"

echo "== 1. Obtaining and verifying pinned sources"
if [ ! -f "$WPA_TB" ]; then
  WPA_TB="$WORK/dl/wpa_supplicant-${WPA_VER}.tar.gz"
  [ -f "$WPA_TB" ] || curl -fsSL "https://w1.fi/releases/wpa_supplicant-${WPA_VER}.tar.gz" -o "$WPA_TB"
fi
echo "$WPA_SHA256  $WPA_TB" | sha256sum -c -

if [ -f "$NL_TB" ]; then
  gzip -dc "$NL_TB" > "$WORK/dl/libnl-tiny.tar"
else
  rm -rf "$WORK/dl/libnl-tiny.git"
  git clone -q --bare https://git.openwrt.org/project/libnl-tiny.git "$WORK/dl/libnl-tiny.git"
  git -C "$WORK/dl/libnl-tiny.git" archive --format=tar --prefix="libnl-tiny-${NL_COMMIT}/" "$NL_COMMIT" > "$WORK/dl/libnl-tiny.tar"
fi
echo "$NL_TAR_SHA256  $WORK/dl/libnl-tiny.tar" | sha256sum -c -

rm -rf "$WORK/src-nl" "$WORK/src-wpa" "$WORK/nl"
mkdir -p "$WORK/src-nl" "$WORK/src-wpa" "$WORK/nl"
tar -xf "$WORK/dl/libnl-tiny.tar" -C "$WORK/src-nl"
tar -xzf "$WPA_TB" -C "$WORK/src-wpa"

NLS="$WORK/src-nl/libnl-tiny-${NL_COMMIT}"
S="$WORK/src-wpa/wpa_supplicant-${WPA_VER}"

# Keep 2.11 L2 multicast compatibility (same as Fuss-Cam build_wpa.sh)
# AND tolerate -EOPNOTSUPP (-95) on NL80211_CMD_UNEXPECTED_FRAME (added in Linux 3.4; our kernel is 3.0.8)
python3 - "$S/wpa_supplicant/config.c" "$S/src/drivers/driver_nl80211.c" <<'PY'
import sys
p_cfg, p_nl = sys.argv[1], sys.argv[2]

with open(p_cfg, "r", encoding="utf-8") as f:
    txt = f.read()
old = "ssid->drop_unicast_ip_in_l2_multicast = true;"
new = "ssid->drop_unicast_ip_in_l2_multicast = false;"
if old not in txt:
    raise RuntimeError("expected drop_unicast_ip_in_l2_multicast assignment not found")
with open(p_cfg, "w", encoding="utf-8") as f:
    f.write(txt.replace(old, new, 1))

with open(p_nl, "r", encoding="utf-8") as f:
    nl = f.read()
old2 = "\tif (nl80211_register_spurious_class3(bss))\n\t\tgoto out_err;"
new2 = "\tif (nl80211_register_spurious_class3(bss) < 0)\n\t\twpa_printf(MSG_DEBUG, \"nl80211: ignoring spurious class3 failure on pre-3.4 kernel\");"
if old2 not in nl:
    raise RuntimeError("expected nl80211_register_spurious_class3 check not found")
nl = nl.replace(old2, new2, 1)

# Tolerate -EOPNOTSUPP (-95) on NL80211_CMD_REGISTER_BEACONS (added in Linux 3.2; optional OLBC snooping)
old3 = (
    "\t\tif (nl80211_register_beacons(bss->drv, w)) {\n"
    "\t\t\tnl_destroy_handles(&w->nl_beacons);\n"
    "\t\t\tnl_cb_put(w->nl_cb);\n"
    "\t\t\tos_free(w);\n"
    "\t\t\treturn NULL;\n"
    "\t\t}\n"
    "\n"
    "\t\tnl80211_register_eloop_read(&w->nl_beacons,\n"
    "\t\t\t\t\t    nl80211_recv_beacons, w, 0);"
)
new3 = (
    "\t\tif (nl80211_register_beacons(bss->drv, w)) {\n"
    "\t\t\twpa_printf(MSG_DEBUG, \"nl80211: ignoring REGISTER_BEACONS failure on pre-3.2 kernel\");\n"
    "\t\t\tnl_destroy_handles(&w->nl_beacons);\n"
    "\t\t} else {\n"
    "\t\t\tnl80211_register_eloop_read(&w->nl_beacons,\n"
    "\t\t\t\t\t\t    nl80211_recv_beacons, w, 0);\n"
    "\t\t}"
)
if old3 not in nl:
    raise RuntimeError("expected nl80211_register_beacons check not found")
nl = nl.replace(old3, new3, 1)
with open(p_nl, "w", encoding="utf-8") as f:
    f.write(nl)
PY

OPT=(-Os -ffunction-sections -fdata-sections -fstack-protector-strong "-ffile-prefix-map=$WORK=/build")

echo "== 2. Building static libnl-tiny.a for ARMv6KZ musl"
srcs=$(sed -n '/^SET(SOURCES/,/^)/p' "$NLS/CMakeLists.txt" | sed -n 's/^[[:space:]]*\([a-z_]*\.c\)$/\1/p')
for f in $srcs; do
  "$CC" "${OPT[@]}" -Wall -Wno-unused-parameter -D_GNU_SOURCE -I"$NLS/include" \
    -c "$NLS/$f" -o "$WORK/nl/${f%.c}.o"
done
"$AR" rcs "$WORK/nl/libnl-tiny.a" "$WORK"/nl/*.o
echo "   libnl-tiny.a: $(stat -c %s "$WORK/nl/libnl-tiny.a") bytes"

echo "== 3. Building wpa_supplicant ${WPA_VER} (CONFIG_AP=y, nl80211+wext)"
tr -d '\r' < "$CFG" > "$S/wpa_supplicant/.config"
export CFLAGS="-MMD -Wall ${OPT[*]}"
export LDFLAGS="-Wl,--gc-sections -L$WORK/nl"
make -C "$S/wpa_supplicant" -j"$(nproc)" V=1 \
  CC="$CC" LDO="$CC" RANLIB="$RANLIB" PKG_CONFIG=true \
  EXTRA_CFLAGS="-I$NLS/include -D_GNU_SOURCE -DNTF_SELF=0x02" \
  wpa_supplicant > "$WORK/make.log" 2>&1 || { tail -n 40 "$WORK/make.log"; exit 1; }

cp "$S/wpa_supplicant/wpa_supplicant" "$WORK/wpa_supplicant.unstripped"
"$STRIP" -s "$S/wpa_supplicant/wpa_supplicant" -o "$OUT"

echo "== 4. Verifying ELF ABI, symbols, and QEMU execution"
file "$OUT"
"$READELF" -d "$OUT" | grep NEEDED || true
syms=$("$READELF" -sW "$WORK/wpa_supplicant.unstripped" | awk '$4 == "FUNC" {print $8}')
for fn in wpa_driver_nl80211_init wpa_driver_wext_init wpa_supplicant_ctrl_iface_init wpa_supplicant_create_ap nl_socket_alloc; do
  grep -qx "$fn" <<< "$syms" || { echo "ERROR: missing symbol $fn"; exit 1; }
done
qemu-arm-static -L "$SYSROOT" "$OUT" -v
qemu-arm-static -L "$SYSROOT" "$OUT" -h | sed -n '/^drivers:/,/^options:/p'
ls -lh "$OUT"
sha256sum "$OUT"
