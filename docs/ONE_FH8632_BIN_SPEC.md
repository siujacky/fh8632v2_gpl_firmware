# `one_fh8632.bin` Stock U-Boot SD-Card Auto-Flash Specification

This document specifies the exact binary layout, version-gating rule, U-Boot environment CRC32 algorithm, and flash safety boundary for **`one_fh8632.bin`**, reverse-engineered directly from the stock Xiaoyi FH8632V2 `U-Boot 2010.06 (Oct 09 2022 - 18:26:13)` (`mtd2`, `TEXT_BASE = 0xA0800000`).

---

## 1. How Stock U-Boot's `auto_update_fw` Works

Disassembly of `mtd2_uboot.bin` at **`0xA080E4E8 – 0xA080E65C`** shows that on **every cold boot**, right after the `Press 'E' to stop autoboot` countdown finishes, stock U-Boot executes `auto_update_fw`:

1. Probes MMC slot 0 (`FH_MMC: 0`) and mounts FAT partition 1 (`mmc 0:1`).
2. Looks for **`one_fh8632.bin`** in the root directory of partition 1.
3. Reads the first **64 bytes** (`0x40`) of `one_fh8632.bin` into DRAM at **`0xA1000000`**.
   - If the file is missing or `< 64` bytes → prints `No find one_fh8632.bin file (n=-1)` and boots normally.
4. Runs `sf probe 0` and `sf read a2000000 0 1000` (reads the first `4 KiB` of SPI NOR `mtd0` into DRAM at **`0xA2000000`**).
5. Compares **one single 32-bit little-endian integer at byte offset `+0x08`** (`*(uint32_t *)0xA1000008` vs `*(uint32_t *)0xA2000008` — the Fullhan `2BL*` bootstrap build UTC timestamp):
   - **If equal (`==`):** prints `new version utc time=<N>`, then **`version same!!!`**, and skips flashing (boots normally). **This is the built-in anti-flash-loop guard** so leaving the microSD card inserted after reboot does *not* re-flash!
   - **If different (`!=`):** prints `new version utc time=<N>`, `old version utc time=<M>`, and `<<<<<<<<update one_fh8632.bin pls wait 2 min and not poweroff>>>>>>`, then executes sequentially:
     ```text
     fatload mmc 0 a1000000 one_fh8632.bin
     sf probe 0
     sf erase 0 7E0000
     sf write a1000000 0 7E0000
     reset
     ```
6. **Zero signature, zero CRC, zero magic check** is enforced by `auto_update_fw` itself—integrity validation is therefore enforced strictly at build time by [`scripts/build_one_fh8632.py`](../scripts/build_one_fh8632.py).

> **Security Note:** Because stock U-Boot `mtd2` remains installed, `auto_update_fw` remains active on every cold boot. Anyone with physical access to the microSD card slot can flash `0x000000–0x7DFFFF` by inserting a FAT32 card containing a `one_fh8632.bin` with a different `+0x08` timestamp. See [`SECURITY_AUDIT.md`](../SECURITY_AUDIT.md).

---

## 2. Exact `0x7E0000` (8,257,536-Byte) Binary Layout

The `XM25QH64C` (`0x204017`) SPI NOR flash is **`8,388,608` bytes (`0x800000`, 8 MiB)**.
Stock U-Boot strictly erases and writes **`0x000000 .. 0x7DFFFF` (`0x7E0000` = `8,257,536` bytes)**, stopping cleanly **128 KiB before the end of flash** so every unit's unique factory **`mtd6` (`mfc`)** and **`mtd7` (`conf`)** partitions remain 100% untouched:

| Partition | Flash Offset | Size (Hex) | Size (Dec) | Contents in `one_fh8632.bin` |
|---|---|---|---|---|
| `mtd0` `bootstrap` | `0x000000` | `0x010000` | `64 KiB` | Generic Fullhan `2BL*OABD` DDR bootstrap with ONLY `+0x08` UTC timestamp bumped from factory `0x640FF534` (`2023-03-14`) → `0x6B132E85` (`2026-12-04`) |
| `mtd1` `uboot-env` | `0x010000` | `0x010000` | `64 KiB` | Deterministic OpenIPC environment block with valid 4-byte LE `CRC32` over `0xFFFC` payload |
| `mtd2` `uboot` | `0x020000` | `0x040000` | `256 KiB` | Untouched generic stock `U-Boot 2010.06` (`0xEA000013` reset vector) |
| `mtd3` `kernel` | `0x060000` | `0x200000` | `2,048 KiB` | OpenIPC Linux `3.0.8` `uImage.fh8833v100` (`1,789,328` B; `300 KiB` free; `0xFF`-padded) |
| `mtd4` `rootfs` | `0x260000` | `0x400000` | `4,096 KiB` | Reproducible XZ+ARM-BCJ SquashFS (`3,809,280` B; `376 KiB` free; `0xFF`-padded) |
| `mtd5` `rootfs_data` | `0x660000` | `0x180000` | `1,536 KiB` | **100% `0xFF` (clean erased SPI NOR)** — OpenIPC `/init` auto-mounts JFFS2 `/overlay` on first boot |
| *End of image* | **`0x7E0000`** | — | **`8,257,536 B`** | **Image ends strictly here** |
| `mtd6` `mfc` | `0x7E0000` | `0x010000` | `64 KiB` | **NOT IN IMAGE — preserved on device** (factory board calibration/identity) |
| `mtd7` `conf` | `0x7F0000` | `0x010000` | `64 KiB` | **NOT IN IMAGE — preserved on device** (factory config) |

---

## 3. `mtd0` Bootstrap Header (`0x000000–0x000027`)

Inspection of factory `mtd0_bootstrap.bin` confirms the 40-byte Fullhan SPI BootROM header has **no CRC covering offset `+0x08`** (each downstream entry in the `0x0100–0x02B8` image table carries its own independent CRC):

| Offset | Value (LE) | Meaning |
|---|---|---|
| `+0x00` | `0x2A4C4232` (`"2BL*"`) | Fullhan BootROM SPI flash table magic |
| `+0x04` | `0x4442414F` (`"OABD"`) | Board/product signature |
| `+0x08` | `0x640FF534` (factory) → **`0x6B132E85`** (v1.0.2; bumped from `0x6B132E83` / `0x6B132E84`) | 32-bit UTC build timestamp compared by `auto_update_fw` |
| `+0x0C` | `0x00000006` | Partition table entry count (`6`) |
| `+0x10` | `0x00000001` | Version / flags |
| `+0x14` | `0x000002C0` | End offset of image table |
| `+0x18` | `0xAA5555AA` | Fixed BootROM header sentinel |
| `+0x1C..+0x27` | `0x00000000...` | Reserved zeros |

---

## 4. `mtd1` U-Boot Environment CRC32 Format (`0x010000–0x01FFFF`)

Disassembly of stock U-Boot's env loader (`0xA080C0EC – 0xA080C210`) proves:
- **`CONFIG_ENV_OFFSET = 0x010000`** (`mtd1`), **`CONFIG_ENV_SIZE = 0x10000`** (`65,536` bytes).
- Bytes `0x0000..0x0003`: 4-byte little-endian standard IEEE 802.3 `zlib.crc32` computed over the remaining **`0xFFFC` (`65,532`) bytes** (`env[4:65536]`).
- Bytes `0x0004..0xFFFF`: `key=value\0` entries terminated by `\0\0` and zero-padded to `65,532` bytes.
- *(Note: stock U-Boot also checks a 2 KiB backup fallback at `0x00E000` only if `mtd1`'s CRC fails. Because `build_one_fh8632.py` writes a valid `0xFFFC` CRC32 at `0x010000`, stock U-Boot loads `mtd1` cleanly with zero `bad CRC` warnings.)*

### Environment Variables Baked into `mtd1`
```text
baudrate=115200
bootargs=console=ttyS0,115200 mem=36M root=/dev/mtdblock4 rootfstype=squashfs ro init=/init mtdparts=spi_flash:64k(bootstrap),64k(uboot-env),256k(uboot),2048k(kernel),4096k(rootfs),1536k(rootfs_data),64k(mfc),64k(conf)
bootcmd=sf probe 0; sf read 0xA1000000 0x60000 0x200000; bootm 0xA1000000
bootdelay=1
ethact=FH EMAC
sensor=mis2008_mipi
stderr=serial
stdin=serial
stdout=serial
```

---

## 5. Building & Auditing `one_fh8632.bin`

```bash
# Assemble and automatically self-verify
python3 scripts/build_one_fh8632.py build \
  --mtd0 /path/to/mtd0_bootstrap.bin \
  --mtd2 /path/to/mtd2_uboot.bin \
  --kernel release/v1.0/uImage.fh8833v100 \
  --rootfs release/v1.0/rootfs.openipc-fuss-fh8632v2.squashfs \
  --output release/v1.0/one_fh8632.bin

# Independently audit any existing one_fh8632.bin
python3 scripts/build_one_fh8632.py verify release/v1.0/one_fh8632.bin
```

`verify` enforces:
1. Exact file length `0x7E0000` (`8,257,536` B).
2. `mtd0` magic (`2BL*OABD`), sentinel (`0xAA5555AA`), and `+0x08 != 0x640FF534`.
3. `mtd1` CRC32 validity and presence of `bootcmd`, `bootargs`, `mtdparts`, and `sensor=mis2008_mipi`.
4. `mtd2` ARM vector (`0xEA000013`) and `one_fh8632.bin` routine presence.
5. `mtd3` legacy `uImage` header magic (`0x27051956`), header CRC32, and data CRC32.
6. `mtd4` SquashFS 4.0 LE superblock (`hsqs`) and valid `bytes_used`.
7. `mtd5` is 100% erased `0xFF` (zero baked credentials or keys).
8. Zero leaked PEM private keys (`BEGIN PRIVATE KEY`, `BEGIN EC PRIVATE KEY`, `BEGIN RSA PRIVATE KEY`) anywhere in the `7.875 MiB` (`8,257,536`-byte) image (enforced via explicit runtime checks even under `python3 -O`).
