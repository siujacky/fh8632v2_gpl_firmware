#!/bin/bash
# SPDX-License-Identifier: MIT
# build_fuss_fh8632.sh - Stages upstream Fuss-Cam (read-only!), applies FH8632V2 OpenIPC adapter,
# and builds BOTH native ASan/UBSan and static ARMv6KZ soft-float (arm1176jzf_s) binaries.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
if [ -z "${SRC_REPO:-}" ]; then
  if [ -d "$HOME/cctv-1-fuss-cam/webapp/on_camera" ]; then SRC_REPO="$HOME/cctv-1-fuss-cam"
  else SRC_REPO="/mnt/c/cctv-1-fuss-cam"; fi
fi
ADAPTER="${ADAPTER:-$SCRIPT_DIR}"
STAGE="${STAGE:-$HOME/fh8632_openipc/fuss_build}"
OUT_WIN="${OUT_WIN:-$REPO_ROOT/out/bin}"
OUT_NAT="$STAGE/native"
Z="${Z:-$HOME/cctv-zig/bin/python}"
READELF="${READELF:-$(command -v arm-openipc-linux-musleabi-readelf || command -v arm-linux-gnueabihf-readelf || command -v readelf || true)}"
STRIP_BIN="${STRIP_BIN:-$(command -v $HOME/fh8632_openipc/toolchain/bin/arm-openipc-linux-musleabi-strip || command -v arm-openipc-linux-musleabi-strip || command -v arm-linux-gnueabihf-strip || true)}"

[ -d "$SRC_REPO/webapp/on_camera" ] || { echo "ERROR: $SRC_REPO missing"; exit 1; }
[ -x "$Z" ] || { echo "ERROR: zig venv $Z missing"; exit 1; }
[ -n "$READELF" ] && [ -x "$READELF" ] || { echo "ERROR: readelf not found (install binutils)"; exit 1; }

echo "== 1. Staging read-only copy of $SRC_REPO -> $STAGE"
rm -rf "$STAGE"
mkdir -p "$STAGE/sdimage" "$STAGE/webapp" "$OUT_WIN" "$OUT_NAT"
cp -a "$SRC_REPO/sdimage/onvif" "$STAGE/sdimage/onvif"
rm -rf "$STAGE/sdimage/onvif/build"
mkdir -p "$STAGE/sdimage/vf/onvifd"
cp -a "$SRC_REPO/sdimage/vf/onvifd/onvifd-vf-health.diff" "$STAGE/sdimage/vf/onvifd/"
[ -f "$SRC_REPO/sdimage/vf/onvifd/test_vf_health.c" ] && cp -a "$SRC_REPO/sdimage/vf/onvifd/test_vf_health.c" "$STAGE/sdimage/vf/onvifd/"
cp -a "$SRC_REPO/webapp/on_camera" "$STAGE/webapp/on_camera"
cp -a "$SRC_REPO/webapp/tlsd" "$STAGE/webapp/tlsd"
cp -a "$SRC_REPO/webapp/fusslink" "$STAGE/webapp/fusslink"
rm -rf "$STAGE/webapp/on_camera/out" "$STAGE/webapp/tlsd/out" "$STAGE/webapp/fusslink/out"

# Copy our clean-room MIT FH8632V2 hardware adapter into staged onvif/
for f in fh8632_hw.h fh8632_hw.c fh8632_ctl.c test_fh8632_hw.c; do
  tr -d '\r' < "$ADAPTER/$f" > "$STAGE/sdimage/onvif/$f"
done

echo "== 2. Applying upstream Fuss-Cam onvifd diffs (0 fuzz, 0 offset) + embedding v0.10-fuss UI"
(cd "$STAGE" && \
  patch -p1 --fuzz=0 < "$STAGE/webapp/on_camera/onvifd-nonvendor-api.diff" && \
  patch -p1 --fuzz=0 < "$STAGE/sdimage/vf/onvifd/onvifd-vf-health.diff")
tr -d '\r' < "$STAGE/webapp/on_camera/index_v09.html" > "$STAGE/sdimage/onvif/web/index.html"
tr -d '\r' < "$STAGE/webapp/on_camera/setup_v09.html" > "$STAGE/sdimage/onvif/web/setup.html"

echo "== 3. Applying FH8632V2 OpenIPC staging patch (Linux 3.0.8 + 36 MiB RAM + PTZ/GPIO/majestic + FH8632V2 Web UI)"
tr -d '\r' < "$ADAPTER/apply_fh8632_patch.py" > "$STAGE/apply_fh8632_patch.py"
python3 "$STAGE/apply_fh8632_patch.py" "$STAGE"
(cd "$STAGE/sdimage/onvif" && python3 -I web/embed.py > /dev/null)

# Compiler wrappers: ARMv6KZ soft-float static musl (exact match for FH8632V2 ARM1176JZF-S + Linux 3.0.8)
arm_cc() {
  "$Z" -m ziglang cc -target arm-linux-musleabi -mcpu=arm1176jzf_s \
    -Os -ffunction-sections -fdata-sections -Wall -Wextra -Werror \
    -DFH8632_BOARD=1 -DCCTV_LOW_RAM=1 "$@"
}
arm_link() {
  # Link unstripped so step 10 can verify symbol table (zero eventfd/timerfd) before stripping.
  "$Z" -m ziglang cc -target arm-linux-musleabi -mcpu=arm1176jzf_s \
    -Os -static -Wl,--gc-sections "$@"
}
nat_cc() {
  gcc -std=gnu11 -pthread -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Wall -Wextra -Werror -DFH8632_BOARD=1 -DCCTV_LOW_RAM=1 "$@"
}

echo "== 4. Building fh8632-ctl & test_fh8632_hw (native ASan/UBSan + ARMv6KZ static)"
nat_cc -I"$STAGE/sdimage/onvif" "$STAGE/sdimage/onvif/fh8632_hw.c" "$STAGE/sdimage/onvif/test_fh8632_hw.c" -o "$OUT_NAT/test_fh8632_hw"
arm_cc -I"$STAGE/sdimage/onvif" -c "$STAGE/sdimage/onvif/fh8632_hw.c" -o "$STAGE/fh8632_hw.arm.o"
arm_cc -I"$STAGE/sdimage/onvif" -c "$STAGE/sdimage/onvif/test_fh8632_hw.c" -o "$STAGE/test_fh8632_hw.arm.o"
arm_link "$STAGE/fh8632_hw.arm.o" "$STAGE/test_fh8632_hw.arm.o" -o "$OUT_NAT/test_fh8632_hw.arm"

arm_cc -I"$STAGE/sdimage/onvif" -c "$STAGE/sdimage/onvif/fh8632_ctl.c" -o "$STAGE/fh8632_ctl.arm.o"
arm_link "$STAGE/fh8632_hw.arm.o" "$STAGE/fh8632_ctl.arm.o" -o "$STAGE/fh8632-ctl"

echo "== 5. Building onvifd v0.10-fuss + FH8632V2 backend (native ASan + ARMv6KZ static)"
ONVIF_SRCS=(onvifd.c cctv_crypto.c cctv_auth.c dhcpd_min.c dnscap_min.c mdns_min.c wpactl_min.c gpio_min.c fh8632_hw.c)
(
  cd "$STAGE/sdimage/onvif"
  mkdir -p "$STAGE/obj_onvif"
  for s in "${ONVIF_SRCS[@]}"; do
    arm_cc -I. -c "$s" -o "$STAGE/obj_onvif/${s%.c}.o"
  done
  arm_link "$STAGE/obj_onvif/"*.o -lm -o "$STAGE/onvifd"
  nat_cc -Wno-format-truncation -I. "${ONVIF_SRCS[@]}" -lm -o "$OUT_NAT/onvifd-native"
)

echo "== 6. Building cctv-mediad (native ASan/UBSan + ARMv6KZ static)"
MEDIAD_SRCS=("$STAGE/webapp/on_camera/cctv_mediad.c" "$STAGE/sdimage/onvif/cctv_crypto.c")
nat_cc -I"$STAGE/sdimage/onvif" "${MEDIAD_SRCS[@]}" -lm -o "$OUT_NAT/cctv-mediad-native"
mkdir -p "$STAGE/obj_mediad"
arm_cc -I"$STAGE/sdimage/onvif" -c "$STAGE/webapp/on_camera/cctv_mediad.c" -o "$STAGE/obj_mediad/cctv_mediad.o"
arm_cc -I"$STAGE/sdimage/onvif" -c "$STAGE/sdimage/onvif/cctv_crypto.c" -o "$STAGE/obj_mediad/cctv_crypto.o"
arm_link "$STAGE/obj_mediad/"*.o -lm -o "$STAGE/cctv-mediad"

echo "== 7. Locating pinned mbedTLS 3.6.3"
MBED=$(bash "$SRC_REPO/webapp/tlsd/fetch_mbedtls.sh" | tail -n 1)
[ -d "$MBED/library" ] || { echo "ERROR: mbedTLS missing at $MBED"; exit 1; }
echo "   mbedTLS: $MBED"

echo "== 8. Building cctv-tlsd (native ASan/UBSan + ARMv6KZ static)"
TLSD_MBED=(
  aes.c asn1parse.c asn1write.c base64.c bignum.c bignum_core.c bignum_mod.c bignum_mod_raw.c
  cipher.c cipher_wrap.c constant_time.c ctr_drbg.c ecdh.c ecdsa.c ecp.c ecp_curves.c
  ecp_curves_new.c entropy.c entropy_poll.c gcm.c md.c oid.c pem.c pk.c pk_ecc.c pk_wrap.c
  pkparse.c pkwrite.c platform.c platform_util.c sha1.c sha256.c sha512.c
  ssl_ciphersuites.c ssl_msg.c ssl_srv.c ssl_tls.c ssl_tls12_server.c
  x509.c x509_create.c x509_crt.c x509write.c x509write_crt.c
)
TLSD_CFLAGS=(-I"$STAGE/webapp/tlsd" -I"$MBED/include" -I"$MBED/library" "-DMBEDTLS_CONFIG_FILE=\"cctv_mbedtls_config.h\"")
mkdir -p "$STAGE/obj_tlsd_nat" "$STAGE/obj_tlsd_arm"
for f in "${TLSD_MBED[@]}"; do
  [ -f "$MBED/library/$f" ] || continue
  b="${f%.c}"
  gcc -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all "${TLSD_CFLAGS[@]}" -c "$MBED/library/$f" -o "$STAGE/obj_tlsd_nat/$b.o"
  "$Z" -m ziglang cc -target arm-linux-musleabi -mcpu=arm1176jzf_s -Os -ffunction-sections -fdata-sections "${TLSD_CFLAGS[@]}" -c "$MBED/library/$f" -o "$STAGE/obj_tlsd_arm/$b.o"
done
nat_cc "${TLSD_CFLAGS[@]}" -c "$STAGE/webapp/tlsd/cctv_tlsd.c" -o "$STAGE/obj_tlsd_nat/cctv_tlsd.o"
gcc -fsanitize=address,undefined -fno-sanitize-recover=all "$STAGE/obj_tlsd_nat/"*.o -o "$OUT_NAT/cctv-tlsd-native"
arm_cc "${TLSD_CFLAGS[@]}" -c "$STAGE/webapp/tlsd/cctv_tlsd.c" -o "$STAGE/obj_tlsd_arm/cctv_tlsd.o"
arm_link "$STAGE/obj_tlsd_arm/"*.o -o "$STAGE/cctv-tlsd"

echo "== 9. Building cctv-fusslink (native ASan/UBSan + ARMv6KZ static)"
FL_MBED=(
  aes.c asn1parse.c asn1write.c base64.c bignum.c bignum_core.c bignum_mod.c bignum_mod_raw.c
  cipher.c cipher_wrap.c constant_time.c ctr_drbg.c ecdh.c ecdsa.c ecp.c ecp_curves.c
  ecp_curves_new.c entropy.c entropy_poll.c gcm.c md.c oid.c pem.c pk.c pk_ecc.c
  pk_wrap.c pkparse.c platform.c platform_util.c rsa.c rsa_alt_helpers.c
  sha1.c sha256.c sha512.c ssl_ciphersuites.c ssl_client.c ssl_msg.c ssl_tls.c
  ssl_tls12_client.c x509.c x509_crt.c
)
FL_CFLAGS=(-I"$STAGE/webapp/fusslink" -I"$STAGE/sdimage/onvif" -I"$MBED/include" -I"$MBED/library" "-DMBEDTLS_CONFIG_FILE=\"fusslink_mbedtls_config.h\"")
mkdir -p "$STAGE/obj_fl_nat" "$STAGE/obj_fl_arm"
for f in "${FL_MBED[@]}"; do
  [ -f "$MBED/library/$f" ] || continue
  b="${f%.c}"
  gcc -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all "${FL_CFLAGS[@]}" -c "$MBED/library/$f" -o "$STAGE/obj_fl_nat/$b.o"
  "$Z" -m ziglang cc -target arm-linux-musleabi -mcpu=arm1176jzf_s -Os -ffunction-sections -fdata-sections "${FL_CFLAGS[@]}" -c "$MBED/library/$f" -o "$STAGE/obj_fl_arm/$b.o"
done
nat_cc "${FL_CFLAGS[@]}" -c "$STAGE/sdimage/onvif/cctv_crypto.c" -o "$STAGE/obj_fl_nat/cctv_crypto.o"
nat_cc "${FL_CFLAGS[@]}" -c "$STAGE/webapp/fusslink/cctv_fusslink.c" -o "$STAGE/obj_fl_nat/cctv_fusslink.o"
gcc -fsanitize=address,undefined -fno-sanitize-recover=all "$STAGE/obj_fl_nat/"*.o -o "$OUT_NAT/cctv-fusslink-native"
arm_cc "${FL_CFLAGS[@]}" -c "$STAGE/sdimage/onvif/cctv_crypto.c" -o "$STAGE/obj_fl_arm/cctv_crypto.o"
arm_cc "${FL_CFLAGS[@]}" -c "$STAGE/webapp/fusslink/cctv_fusslink.c" -o "$STAGE/obj_fl_arm/cctv_fusslink.o"
arm_link "$STAGE/obj_fl_arm/"*.o -o "$STAGE/cctv-fusslink"

echo "== 10. Verifying ARMv6KZ soft-float static ABI + zero eventfd/timerfd (pre-strip) & stripping"
for name in onvifd cctv-mediad cctv-tlsd cctv-fusslink fh8632-ctl; do
  b="$STAGE/$name"
  file "$b" | grep -q "ARM.*statically linked" || { echo "FAIL: $name not static ARM"; file "$b"; exit 1; }
  attrs=$("$READELF" -A "$b")
  if grep -q "VFP registers" <<< "$attrs"; then
    echo "FAIL: $name uses hard-float VFP ABI!"; exit 1
  fi
  if "$READELF" -sW "$b" | awk '{print $8}' | grep -Eq '^(eventfd2?|timerfd_create)$'; then
    echo "FAIL: $name links eventfd/timerfd symbol!"; exit 1
  fi
  if [ -n "$STRIP_BIN" ] && [ -x "$STRIP_BIN" ]; then
    "$STRIP_BIN" -s "$b" -o "$OUT_WIN/$name"
  else
    "$Z" -m ziglang objcopy --strip-all "$b" "$OUT_WIN/$name"
  fi
  chmod 755 "$OUT_WIN/$name"
  printf "   %-15s %7d bytes  (%s)\n" "$name" "$(stat -c %s "$OUT_WIN/$name")" "$(grep -E 'Tag_CPU_name|Tag_CPU_arch:' <<< "$attrs" | tr '\n' ' ')"
done
SUM_BINS=(onvifd cctv-mediad cctv-tlsd cctv-fusslink fh8632-ctl)
for opt_bin in cctv-wpa wpa_supplicant; do
  [ -f "$OUT_WIN/$opt_bin" ] && SUM_BINS+=("$opt_bin")
done
(cd "$OUT_WIN" && sha256sum "${SUM_BINS[@]}" | tee SHA256SUMS)

echo "== 11. Quick smoke run of test_fh8632_hw (native ASan/UBSan + ARMv6KZ QEMU)"
"$OUT_NAT/test_fh8632_hw"
qemu-arm-static "$OUT_NAT/test_fh8632_hw.arm"

echo "== STEP 4 COMPLETE: ALL 5 FH8632V2 FUSS-CAM BINARIES BUILT & VERIFIED =="
