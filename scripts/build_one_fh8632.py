#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""
build_one_fh8632.py - Deterministic builder & auditor for the Xiaoyi FH8632V2
stock U-Boot SD-card auto-flash image (`one_fh8632.bin`, 0x7E0000 = 8,257,536 B).

Reverse-engineered directly from stock U-Boot 2010.06 (`mtd2_uboot.bin`,
`auto_update_fw` @ 0xa080e4e8-0xa080e65c and env CRC loader @ 0xa080c0ec-0xa080c210):

  0x000000 .. 0x00FFFF  (  64 KiB)  mtd0: bootstrap  (offset +0x08 UTC timestamp bumped)
  0x010000 .. 0x01FFFF  (  64 KiB)  mtd1: uboot-env  (4B LE CRC32 over 0xFFFC payload)
  0x020000 .. 0x05FFFF  ( 256 KiB)  mtd2: uboot      (untouched stock U-Boot 2010.06)
  0x060000 .. 0x25FFFF  (2048 KiB)  mtd3: kernel     (OpenIPC Linux 3.0.8 uImage)
  0x260000 .. 0x65FFFF  (4096 KiB)  mtd4: rootfs     (Reproducible XZ SquashFS)
  0x660000 .. 0x7DFFFF  (1536 KiB)  mtd5: rootfs_data(All 0xFF -> auto JFFS2 on 1st boot)
  ---------------------------------------------------------------------------
  0x7E0000 .. 0x7EFFFF  (  64 KiB)  mtd6: mfc        **EXCLUDED / PRESERVED ON DEVICE**
  0x7F0000 .. 0x7FFFFF  (  64 KiB)  mtd7: conf       **EXCLUDED / PRESERVED ON DEVICE**

On boot, stock U-Boot checks `one_fh8632.bin` on FAT32 partition 1 (`mmc 0:1`),
compares the 32-bit little-endian UTC timestamp at offset +0x08 against SPI NOR
offset +0x08, and if different runs:
  fatload mmc 0 a1000000 one_fh8632.bin
  sf probe 0
  sf erase 0 7E0000
  sf write a1000000 0 7E0000
  reset
On subsequent boots, +0x08 matches SPI NOR -> prints "version same!!!" and boots
straight into OpenIPC + Fuss-Cam even if the microSD card remains inserted.
"""

from __future__ import annotations

import argparse
import datetime
import hashlib
import os
import struct
import tempfile
import zlib

FACTORY_UTC_TIMESTAMP = 0x640FF534  # 2023-03-14 04:16:52 UTC (factory mtd0_bootstrap.bin)
DEFAULT_RELEASE_UTC   = 0x6B132E84  # 2026-12-04 21:20:04 UTC (OpenIPC + Fuss-Cam v1.0.1)

MTD0_OFF, MTD0_LEN = 0x000000, 0x010000  #   64 KiB bootstrap
MTD1_OFF, MTD1_LEN = 0x010000, 0x010000  #   64 KiB uboot-env
MTD2_OFF, MTD2_LEN = 0x020000, 0x040000  #  256 KiB uboot
MTD3_OFF, MTD3_LEN = 0x060000, 0x200000  # 2048 KiB kernel
MTD4_OFF, MTD4_LEN = 0x260000, 0x400000  # 4096 KiB rootfs
MTD5_OFF, MTD5_LEN = 0x660000, 0x180000  # 1536 KiB rootfs_data
TOTAL_LEN          = 0x7E0000            # 8,257,536 bytes (stops strictly before mtd6/mtd7!)

if MTD5_OFF + MTD5_LEN != TOTAL_LEN:
    raise RuntimeError("Internal partition table mismatch: MTD5_OFF + MTD5_LEN != TOTAL_LEN")

OPENIPC_ENV_LINES = [
    "baudrate=115200",
    (
        "bootargs=console=ttyS0,115200 mem=36M root=/dev/mtdblock4 "
        "rootfstype=squashfs ro init=/init "
        "mtdparts=spi_flash:64k(bootstrap),64k(uboot-env),256k(uboot),"
        "2048k(kernel),4096k(rootfs),1536k(rootfs_data),64k(mfc),64k(conf)"
    ),
    "bootcmd=sf probe 0; sf read 0xA1000000 0x60000 0x200000; bootm 0xA1000000",
    "bootdelay=1",
    "ethact=FH EMAC",
    "sensor=mis2008_mipi",
    "stderr=serial",
    "stdin=serial",
    "stdout=serial",
]

FORBIDDEN_SECRETS = [
    b"BEGIN PRIVATE KEY",
    b"BEGIN EC PRIVATE KEY",
    b"BEGIN RSA PRIVATE KEY",
]


def _require(cond: bool, msg: str) -> None:
    if not cond:
        raise SystemExit(msg)


def _read_bytes(path: str) -> bytes:
    with open(path, "rb") as f:
        return f.read()


def sha256_hex(buf: bytes) -> str:
    return hashlib.sha256(buf).hexdigest()


def build_uboot_env(lines: list[str], total_size: int = MTD1_LEN) -> bytes:
    """Build stock U-Boot 2010.06 SPI NOR env block: 4B LE CRC32 + 0xFFFC NUL-padded payload."""
    payload_len = total_size - 4
    body = b"\x00".join(s.encode("ascii") for s in lines) + b"\x00\x00"
    if len(body) > payload_len:
        raise ValueError(f"U-Boot env too large: {len(body)} > {payload_len}")
    payload = body.ljust(payload_len, b"\x00")
    crc = zlib.crc32(payload) & 0xFFFFFFFF
    return struct.pack("<I", crc) + payload


def verify_uimage(buf: bytes) -> tuple[int, str]:
    """Verify legacy U-Boot uImage header + data CRC32; return (total_size, name)."""
    if len(buf) < 64:
        raise ValueError("uImage truncated (<64 bytes)")
    magic, hcrc, ts, dsize, load, ep, dcrc, os_, arch, img_type, comp = struct.unpack(
        ">IIIIIIIBBBB", buf[:32]
    )
    if magic != 0x27051956:
        raise ValueError(f"Bad uImage magic: 0x{magic:08x} (expected 0x27051956)")
    hdr_zero = bytearray(buf[:64])
    hdr_zero[4:8] = b"\x00\x00\x00\x00"
    calc_hcrc = zlib.crc32(hdr_zero) & 0xFFFFFFFF
    if calc_hcrc != hcrc:
        raise ValueError(f"uImage header CRC mismatch: calc 0x{calc_hcrc:08x} != 0x{hcrc:08x}")
    if 64 + dsize > len(buf):
        raise ValueError(f"uImage data truncated: need {64 + dsize}, have {len(buf)}")
    calc_dcrc = zlib.crc32(buf[64 : 64 + dsize]) & 0xFFFFFFFF
    if calc_dcrc != dcrc:
        raise ValueError(f"uImage data CRC mismatch: calc 0x{calc_dcrc:08x} != 0x{dcrc:08x}")
    name = buf[32:64].split(b"\x00", 1)[0].decode("ascii", "replace")
    return 64 + dsize, name


def verify_squashfs(buf: bytes) -> int:
    """Verify SquashFS 4.0 LE superblock magic & bytes_used; return bytes_used."""
    if len(buf) < 96:
        raise ValueError("SquashFS truncated (<96 bytes)")
    if buf[:4] != b"hsqs":
        raise ValueError(f"Bad SquashFS magic: {buf[:4]!r} (expected b'hsqs')")
    bytes_used = struct.unpack_from("<Q", buf, 40)[0]
    if bytes_used == 0 or bytes_used > len(buf):
        raise ValueError(f"Invalid SquashFS bytes_used={bytes_used} (slice len {len(buf)})")
    return bytes_used


def build_image(args: argparse.Namespace) -> None:
    if not (0 < args.timestamp < 0xFFFFFFFF):
        raise SystemExit(
            f"ERROR: --timestamp 0x{args.timestamp:X} out of valid 32-bit range (0x00000001..0xFFFFFFFE)"
        )
    if args.timestamp == FACTORY_UTC_TIMESTAMP:
        raise SystemExit(
            "ERROR: --timestamp matches factory 0x640FF534; stock U-Boot would skip flashing!"
        )

    mtd0_raw = _read_bytes(args.mtd0)
    mtd2_raw = _read_bytes(args.mtd2)
    uimage   = _read_bytes(args.kernel)
    rootfs   = _read_bytes(args.rootfs)

    if len(mtd0_raw) != MTD0_LEN:
        raise SystemExit(f"ERROR: mtd0 must be {MTD0_LEN} bytes, got {len(mtd0_raw)}")
    if mtd0_raw[:8] != b"2BL*OABD":
        raise SystemExit(f"ERROR: mtd0 magic mismatch: {mtd0_raw[:8]!r} (expected b'2BL*OABD')")
    if mtd0_raw[0x18:0x1C] != b"\xaa\x55\x55\xaa":
        raise SystemExit(f"ERROR: mtd0 sentinel at +0x18 mismatch: {mtd0_raw[0x18:0x1C].hex()}")

    mtd0 = bytearray(mtd0_raw)
    struct.pack_into("<I", mtd0, 8, args.timestamp)

    mtd1 = build_uboot_env(OPENIPC_ENV_LINES, MTD1_LEN)

    if len(mtd2_raw) != MTD2_LEN:
        raise SystemExit(f"ERROR: mtd2 must be {MTD2_LEN} bytes, got {len(mtd2_raw)}")
    if struct.unpack_from("<I", mtd2_raw, 0)[0] != 0xEA000013:
        raise SystemExit(f"ERROR: mtd2 ARM reset vector mismatch: 0x{struct.unpack_from('<I', mtd2_raw, 0)[0]:08x}")
    if b"U-Boot 2010.06" not in mtd2_raw:
        raise SystemExit("ERROR: mtd2 does not contain expected 'U-Boot 2010.06' banner")

    uimage_sz, uimage_name = verify_uimage(uimage)
    if len(uimage) > MTD3_LEN:
        raise SystemExit(f"ERROR: uImage ({len(uimage)} B) exceeds mtd3 ({MTD3_LEN} B)")
    mtd3 = uimage.ljust(MTD3_LEN, b"\xff")

    sq_used = verify_squashfs(rootfs)
    if len(rootfs) > MTD4_LEN:
        raise SystemExit(f"ERROR: SquashFS ({len(rootfs)} B) exceeds mtd4 ({MTD4_LEN} B)")
    mtd4 = rootfs.ljust(MTD4_LEN, b"\xff")

    mtd5 = b"\xff" * MTD5_LEN

    image = bytes(mtd0) + mtd1 + mtd2_raw + mtd3 + mtd4 + mtd5
    _require(len(image) == TOTAL_LEN, f"ERROR: assembled image length {len(image)} != {TOTAL_LEN}")

    out_abs = os.path.abspath(args.output)
    out_dir = os.path.dirname(out_abs)
    os.makedirs(out_dir, exist_ok=True)
    fd, tmp_path = tempfile.mkstemp(prefix=".one_fh8632.", suffix=".tmp", dir=out_dir)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(image)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp_path, out_abs)
    except Exception:
        try:
            os.unlink(tmp_path)
        except OSError:
            pass
        raise

    ts_str = datetime.datetime.fromtimestamp(args.timestamp, datetime.timezone.utc).strftime("%Y-%m-%d %H:%M:%S UTC")
    print(f"Built {args.output} ({len(image):,} bytes = 0x{len(image):06X})")
    print(f"  SHA-256: {sha256_hex(image)}")
    print(f"  mtd0 (+0x08 UTC): 0x{args.timestamp:08X} ({ts_str}) != factory 0x{FACTORY_UTC_TIMESTAMP:08X}")
    print(f"  mtd1 (uboot-env): CRC32=0x{struct.unpack_from('<I', mtd1, 0)[0]:08X} ({len(OPENIPC_ENV_LINES)} vars)")
    print(f"  mtd2 (uboot)    : {MTD2_LEN:,} B (sha256 {sha256_hex(mtd2_raw)[:16]}...)")
    print(f"  mtd3 (kernel)   : {len(uimage):,} / {MTD3_LEN:,} B ({(MTD3_LEN - len(uimage)) // 1024} KiB free, '{uimage_name}')")
    print(f"  mtd4 (rootfs)   : {len(rootfs):,} / {MTD4_LEN:,} B ({(MTD4_LEN - len(rootfs)) // 1024} KiB free, bytes_used={sq_used:,})")
    print(f"  mtd5 (overlay)  : {MTD5_LEN:,} B erased 0xFF (clean JFFS2 on first boot)")
    print("  mtd6/mtd7       : EXCLUDED (factory mfc/conf at 0x7E0000-0x7FFFFF preserved)")

    verify_image(args.output, ref_mtd0=mtd0_raw, ref_mtd2=mtd2_raw, ref_kernel=uimage, ref_rootfs=rootfs)


def verify_image(
    path: str,
    ref_mtd0: bytes | None = None,
    ref_mtd2: bytes | None = None,
    ref_kernel: bytes | None = None,
    ref_rootfs: bytes | None = None,
) -> None:
    data = _read_bytes(path)
    _require(len(data) == TOTAL_LEN, f"VERIFY FAIL: size {len(data)} != 0x{TOTAL_LEN:06X} ({TOTAL_LEN})")

    m0 = data[MTD0_OFF : MTD0_OFF + MTD0_LEN]
    m1 = data[MTD1_OFF : MTD1_OFF + MTD1_LEN]
    m2 = data[MTD2_OFF : MTD2_OFF + MTD2_LEN]
    m3 = data[MTD3_OFF : MTD3_OFF + MTD3_LEN]
    m4 = data[MTD4_OFF : MTD4_OFF + MTD4_LEN]
    m5 = data[MTD5_OFF : MTD5_OFF + MTD5_LEN]

    # 1. mtd0 checks
    _require(m0[:8] == b"2BL*OABD", f"VERIFY FAIL: mtd0 magic {m0[:8]!r}")
    _require(m0[0x18:0x1C] == b"\xaa\x55\x55\xaa", "VERIFY FAIL: mtd0 sentinel")
    utc = struct.unpack_from("<I", m0, 8)[0]
    _require(0 < utc < 0xFFFFFFFF, f"VERIFY FAIL: +0x08 UTC timestamp 0x{utc:08X} invalid")
    _require(utc != FACTORY_UTC_TIMESTAMP, "VERIFY FAIL: +0x08 equals factory UTC timestamp")
    if ref_mtd0 is not None:
        _require(
            m0[:8] == ref_mtd0[:8] and m0[12:] == ref_mtd0[12:],
            "VERIFY FAIL: mtd0 bytes outside +0x08 modified!",
        )

    # 2. mtd1 U-Boot env CRC32 + keys
    stored_crc = struct.unpack_from("<I", m1, 0)[0]
    calc_crc = zlib.crc32(m1[4:]) & 0xFFFFFFFF
    _require(stored_crc == calc_crc, f"VERIFY FAIL: mtd1 CRC 0x{stored_crc:08x} != 0x{calc_crc:08x}")
    env_pairs = [x.decode("ascii") for x in m1[4:].split(b"\x00\x00", 1)[0].split(b"\x00") if x]
    env_map = dict(p.split("=", 1) for p in env_pairs if "=" in p)
    _require(env_map.get("sensor") == "mis2008_mipi", "VERIFY FAIL: env sensor != mis2008_mipi")
    _require("root=/dev/mtdblock4" in env_map.get("bootargs", ""), "VERIFY FAIL: env bootargs missing root=/dev/mtdblock4")
    _require(
        "2048k(kernel),4096k(rootfs),1536k(rootfs_data)" in env_map.get("bootargs", ""),
        "VERIFY FAIL: mtdparts mismatch",
    )
    _require(
        "sf read 0xA1000000 0x60000 0x200000" in env_map.get("bootcmd", ""),
        "VERIFY FAIL: bootcmd mismatch",
    )

    # 3. mtd2 U-Boot
    _require(struct.unpack_from("<I", m2, 0)[0] == 0xEA000013, "VERIFY FAIL: mtd2 vector")
    _require(b"one_fh8632.bin" in m2, "VERIFY FAIL: mtd2 missing auto_update_fw")
    if ref_mtd2 is not None:
        _require(m2 == ref_mtd2, "VERIFY FAIL: mtd2 differs from reference")

    # 4. mtd3 uImage
    try:
        u_sz, u_name = verify_uimage(m3)
    except ValueError as e:
        raise SystemExit(f"VERIFY FAIL: {e}") from e
    _require(all(b == 0xFF for b in m3[u_sz:]), "VERIFY FAIL: mtd3 trailing padding not 0xFF")
    if ref_kernel is not None:
        _require(m3[: len(ref_kernel)] == ref_kernel, "VERIFY FAIL: mtd3 differs from reference uImage")

    # 5. mtd4 SquashFS
    try:
        sq_used = verify_squashfs(m4)
    except ValueError as e:
        raise SystemExit(f"VERIFY FAIL: {e}") from e
    if ref_rootfs is not None:
        _require(m4[: len(ref_rootfs)] == ref_rootfs, "VERIFY FAIL: mtd4 differs from reference SquashFS")
        _require(all(b == 0xFF for b in m4[len(ref_rootfs) :]), "VERIFY FAIL: mtd4 trailing padding not 0xFF")

    # 6. mtd5 erased 0xFF
    _require(m5 == b"\xff" * MTD5_LEN, "VERIFY FAIL: mtd5 is not clean erased 0xFF")

    # 7. Privacy / secret scan across entire 7.875 MiB image
    for needle in FORBIDDEN_SECRETS:
        idx = data.find(needle)
        if idx != -1:
            raise SystemExit(f"VERIFY FAIL: forbidden secret/PII pattern {needle!r} found at offset 0x{idx:X}!")

    print(f"VERIFY PASS: {path}")
    print(
        f"  Size={len(data):,} B (0x{len(data):06X}) | UTC+0x08=0x{utc:08X} | "
        f"mtd1 CRC32=0x{stored_crc:08X} | uImage='{u_name}' ({u_sz:,} B) | "
        f"SquashFS={sq_used:,} B | mtd5=100% 0xFF | 0 leaked secrets"
    )


def main() -> None:
    ap = argparse.ArgumentParser(description="Build & verify Xiaoyi FH8632V2 one_fh8632.bin SD auto-flash image")
    sub = ap.add_subparsers(dest="cmd", required=True)

    b = sub.add_parser("build", help="Assemble and verify one_fh8632.bin")
    b.add_argument("--mtd0", required=True, help="Factory 64 KiB mtd0_bootstrap.bin")
    b.add_argument("--mtd2", required=True, help="Factory 256 KiB mtd2_uboot.bin")
    b.add_argument("--kernel", required=True, help="OpenIPC uImage.fh8833v100")
    b.add_argument("--rootfs", required=True, help="Reproducible rootfs.openipc-fuss-fh8632v2.squashfs")
    b.add_argument("--output", required=True, help="Output path for one_fh8632.bin")
    b.add_argument(
        "--timestamp",
        type=lambda s: int(s, 0),
        default=DEFAULT_RELEASE_UTC,
        help=(
            f"32-bit UTC timestamp at mtd0+0x08 (default 0x{DEFAULT_RELEASE_UTC:08X}, "
            f"must be 1..0xFFFFFFFE and != factory 0x{FACTORY_UTC_TIMESTAMP:08X})"
        ),
    )

    v = sub.add_parser("verify", help="Audit an existing one_fh8632.bin")
    v.add_argument("image", help="Path to one_fh8632.bin")

    args = ap.parse_args()
    if args.cmd == "build":
        build_image(args)
    else:
        verify_image(args.image)


if __name__ == "__main__":
    main()
