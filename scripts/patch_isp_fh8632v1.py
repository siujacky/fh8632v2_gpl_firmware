#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""
Prepare stock Fullhan FH8632_IPC_V1.1 isp.ko (build g0a6296d, extracted from
stock mtd4 /home/base/ko/isp.ko) for loading into OpenIPC Linux 3.0.8
(CONFIG_MODVERSIONS=n, ARMv6).

- Strips the __versions section (MODVERSIONS CRCs)
- Updates .modinfo vermagic from:
    'vermagic=3.0.8 mod_unload modversions ARMv6 '
  to:
    'vermagic=3.0.8 mod_unload ARMv6 ' (NUL-padded in place)
- Verifies struct module (__this_module) size == 292 bytes and zero __versions
"""
import os
import subprocess
import sys
import tempfile

HOME_DIR = os.path.expanduser("~")
TC_BIN = os.environ.get("TOOLCHAIN_BIN", os.path.join(HOME_DIR, "fh8632_openipc/toolchain/bin"))
OBJCOPY = os.environ.get("OBJCOPY", os.path.join(TC_BIN, "arm-linux-objcopy"))
READELF = os.environ.get("READELF", os.path.join(TC_BIN, "arm-linux-readelf"))
DEFAULT_SRC = os.environ.get("SRC", os.path.join(HOME_DIR, "fh8632_openipc/stock_extract/mtd4_home/base/ko/isp.ko"))
DEFAULT_DST = os.environ.get("DST", os.path.join(os.getcwd(), "firmware/isp_fh8632v1.ko"))

OLD_MAGIC = b"vermagic=3.0.8 mod_unload modversions ARMv6 \x00"
NEW_MAGIC = b"vermagic=3.0.8 mod_unload ARMv6 \x00"


def main() -> None:
    src = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_SRC
    dst = sys.argv[2] if len(sys.argv) > 2 else DEFAULT_DST

    dst_dir = os.path.dirname(os.path.abspath(dst))
    os.makedirs(dst_dir, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="patch_isp_") as tmpdir:
        tmp = os.path.join(tmpdir, "isp_fh8632v1_stripped.ko")
        subprocess.check_call([OBJCOPY, "--remove-section=__versions", src, tmp])

        with open(tmp, "rb") as f:
            data = bytearray(f.read())

        idx = data.find(OLD_MAGIC)
        if idx < 0:
            sys.exit("ERROR: expected vermagic string not found in isp.ko")
        padded = NEW_MAGIC + b"\x00" * (len(OLD_MAGIC) - len(NEW_MAGIC))
        if len(padded) != len(OLD_MAGIC):
            sys.exit("ERROR: internal vermagic padding length mismatch")
        data[idx : idx + len(OLD_MAGIC)] = padded

        with open(dst, "wb") as f:
            f.write(data)

    # Verify stripped sections and __this_module ABI size on the same symbol row
    secs = subprocess.check_output([READELF, "-SW", dst]).decode("utf-8", errors="replace")
    if "__versions" in secs:
        sys.exit("ERROR: __versions still present!")
    syms = subprocess.check_output([READELF, "-sW", dst]).decode("utf-8", errors="replace")
    if not any("292 OBJECT  GLOBAL DEFAULT" in ln and "__this_module" in ln for ln in syms.splitlines()):
        sys.exit("ERROR: __this_module size != 292 bytes!")
    modinfo = subprocess.check_output([OBJCOPY, "-O", "binary", "-j", ".modinfo", dst, "/dev/stdout"])
    entries = [x.decode("ascii", errors="replace") for x in modinfo.split(b"\x00") if x]
    print(f"OK: wrote {dst} ({len(data)} bytes)")
    print("modinfo:", entries)


if __name__ == "__main__":
    main()
