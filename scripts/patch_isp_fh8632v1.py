#!/usr/bin/env python3
"""
Prepare pure Fullhan FH8632_IPC_V1.1 isp.ko (build g0a6296d) for loading into
OpenIPC Linux 3.0.8 (CONFIG_MODVERSIONS=n, ARMv6).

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

OBJCOPY = "/home/dell/fh8632_openipc/toolchain/bin/arm-linux-objcopy"
READELF = "/home/dell/fh8632_openipc/toolchain/bin/arm-linux-readelf"
SRC = "/home/dell/fh8632_openipc/stock_extract/mtd4_home/base/ko/isp.ko"
DST = "/mnt/c/fh8632v2/openipc_fuss/firmware/isp_fh8632v1.ko"

OLD_MAGIC = b"vermagic=3.0.8 mod_unload modversions ARMv6 \x00"
NEW_MAGIC = b"vermagic=3.0.8 mod_unload ARMv6 \x00"

def main():
    os.makedirs(os.path.dirname(DST), exist_ok=True)
    tmp = "/tmp/isp_fh8632v1_stripped.ko"
    subprocess.check_call([OBJCOPY, "--remove-section=__versions", SRC, tmp])

    data = bytearray(open(tmp, "rb").read())
    idx = data.find(OLD_MAGIC)
    if idx < 0:
        sys.exit("ERROR: expected vermagic string not found in isp.ko")
    padded = NEW_MAGIC + b"\x00" * (len(OLD_MAGIC) - len(NEW_MAGIC))
    assert len(padded) == len(OLD_MAGIC)
    data[idx:idx + len(OLD_MAGIC)] = padded

    with open(DST, "wb") as f:
        f.write(data)

    # Verify
    secs = subprocess.check_output([READELF, "-SW", DST]).decode()
    if "__versions" in secs:
        sys.exit("ERROR: __versions still present!")
    syms = subprocess.check_output([READELF, "-sW", DST]).decode()
    if "292 OBJECT  GLOBAL DEFAULT" not in syms or "__this_module" not in syms:
        sys.exit("ERROR: __this_module size mismatch!")
    modinfo = subprocess.check_output([OBJCOPY, "-O", "binary", "-j", ".modinfo", DST, "/dev/stdout"])
    entries = [x.decode("ascii", errors="replace") for x in modinfo.split(b"\x00") if x]
    print(f"OK: wrote {DST} ({len(data)} bytes)")
    print("modinfo:", entries)

if __name__ == "__main__":
    main()
