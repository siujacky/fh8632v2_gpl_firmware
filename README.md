# Xiaoyi Fullhan FH8632V2 Open Local Firmware (`OpenIPC fh8833v100 + Fuss-Cam v1.0`)

100% cloud-free, open-source-driven local firmware, clean-room ISP v1 engine, AP-capable `wpa_supplicant 2.12`, and zero-UART SD-card flasher for **Xiaoyi / Yi / Kami Fullhan `FH8632V2`** Pan & Tilt Wi-Fi IP cameras (`MIS2008` 1080p MIPI + `SSV6006C` USB Wi-Fi + `XM25QH64C` 8 MiB SPI NOR + PTZ).

- **Zero Xiaoyi Cloud / P2P / Telemetry / Bandwidth Relay:** All vendor cloud binaries (`cloud`, `p2p_tnp`, `oss`, `rmm`, `dispatch`, `watch_process`, `fserver`, `inetd`) are completely removed. Outbound internet routing and China DNS are gone (`0` Xiaoyi binaries verified at build time).
- **No Case Opening Required:** Copy [`release/v1.0/one_fh8632.bin`](release/v1.0/one_fh8632.bin) onto a FAT32 microSD card and power on — stock U-Boot flashes `mtd0..mtd5` automatically while **preserving your unit's factory `mtd6` (`mfc`) and `mtd7` (`conf`) intact**.
- **True-Color 1080p Clean-Room ISP v1 Engine:** Original `GPL-3.0-only` FH8632V2 ISP v1 engine (`isp_fh8632v1/`, built against `OpenIPC/openfullhan` headers) with hardware BLC, `AWB0`-metered Auto-Exposure, `GRBG` Grey-World AWB, 160-node IEC 61966-2-1 sRGB 2.2 Gamma LUT, and YNR 2D denoise — streaming `1920×1080 @ 20 fps` HD + `640×360 @ 15 fps` SD H.264 + 8 kHz PCMU audio with **0 lost frames** and **`~24 MiB` free RAM**.
- **Full Local Control (`Fuss-Cam v0.10-fuss`):** Web UI (`https://<ip>/` self-generated ECDSA P-256 HTTPS + WSS fMP4/PCMU live view), RTSP (`/stream=0` HD, `/stream=1` SD), ONVIF + WS-Discovery + mDNS, PTZ auto-calibration & 8 presets, offline Swagger/OpenAPI 3.0.3 (`/docs` & `/openapi.json`), **phone-friendly `CCTV-Setup-XXXX` AP Wi-Fi onboarding (`192.168.4.1`)**, and an **armed 60 s Synopsys DesignWare hardware watchdog (`fh_wdt`)** with automatic RTSP health recovery.

> **IMPORTANT — Read [`SECURITY_AUDIT.md`](SECURITY_AUDIT.md) before deploying on a live network!**
> Set a Web UI password in **Settings → Password**, set a root password and lock down Dropbear SSH (OpenIPC ships with blank root password `-B` on `:22`; install keys in `/root/.ssh/authorized_keys` and remove `-B`), and place cameras on an isolated VLAN with no internet access (unauthenticated LAN RTSP `:554` and `majestic` `:8080`).

---

## 1. Hardware Platform

| Component | Verified Hardware |
|---|---|
| **SoC / CPU** | Fullhan `FH8632V2` (`plat_id = 0x46488302`, ARM1176JZF-S ARMv6KZ, `479 BogoMIPS`) + ARC RT-Thread DSP |
| **DRAM** | `64 MiB` (`36 MiB` Linux + `27,584 KiB` VMM + `64 KiB` VBus ring + `1 MiB` ARC `0xA3F00000`) |
| **SPI NOR Flash** | XMC `XM25QH64C` (`8 MiB`, JEDEC `0x204017`, `128 × 64 KiB` sectors) |
| **Sensor** | `MIS2008` `1920×1080 @ 20 fps`, `GRBG` Bayer, 2-lane MIPI CSI-2 (`i2c-0` `0x30`, reset `GPIO13`) |
| **ISP** | Fullhan ISP v1 (`ISPP @ 0xE8400000` IRQ 7, `ISPF @ 0xE8500000` IRQ 8) |
| **Wi-Fi** | iComm-semi `SSV6006C` internal USB (`8065:6000`, `ssv6x5x.ko`, STA + AP mode via `wpa_supplicant 2.12`) |
| **PTZ Steppers** | **Dual independent motors:** Pan (`3680` half-steps) via `/dev/fh_pwm` (`PWM1/2/4/5`, `1250 us`/step = `10 ms` cycle, 37.5% duty); Tilt (`1040` half-steps) via 4-GPIO 8-phase half-step wave (`GPIO46/41/34/17`, `1180 us` UP / `1150 us` DOWN, coils de-energized on stop); stock home defaults `def_x=55%` (`-0.10`), `def_y=10%` (`-0.80`) |
| **Watchdog** | Synopsys DesignWare `fh_wdt.0` (`/dev/watchdog0 -> /dev/watchdog`, `60 s` timeout, fed every `5 s`) |
| **Kernel** | OpenIPC `fh8833v100` Linux `3.0.8` (`XM25QH64C` SPI NOR + `30 MHz` FH8833 UART clock) |
| **UART Console** | `115200 8N1` (`ttyS0`, 3.3 V TTL); U-Boot interrupt key: **`E`** |

---

## 2. Quick Start: Flash Without Opening the Case (MicroSD Card)

> Verified on live Xiaoyi `FH8632V2` hardware (`U-Boot 2010.06 (Oct 09 2022 - 18:26:13)`). Preserves your unit's factory `mtd6` (`mfc`) and `mtd7` (`conf`) untouched (verified bit-for-bit by SHA-256).

### Step 1: Prepare a FAT32 microSD Card
1. Format a microSD card (≤ 32 GB, MBR) with a **FAT32** first partition.
2. Copy [`release/v1.0/one_fh8632.bin`](release/v1.0/one_fh8632.bin) (`8,257,536` bytes) to the **root** of partition 1.
3. Verify its SHA-256 against [`release/v1.0/SHA256SUMS.txt`](release/v1.0/SHA256SUMS.txt) and safely eject the card.

### Step 2: Auto-Flash on Power-On
1. Power off the camera, insert the microSD card, and power on.
2. **Do not unplug power for ~2 minutes.** Stock U-Boot (`auto_update_fw`) detects `one_fh8632.bin`, checks offset `+0x08` (`0x6B132E86 != 0x640FF534` factory timestamp, and `!= 0x6B132E83` / `0x6B132E84` / `0x6B132E85` so earlier v1.0–v1.0.2 units also auto-upgrade cleanly), erases & writes `0x000000–0x7DFFFF`, and automatically reboots.
3. On reboot, U-Boot sees the matching timestamp (`version same!!!`) and boots directly into OpenIPC + Fuss-Cam even if the microSD card is still inserted. You can remove the card (or delete `one_fh8632.bin`) once booted.

### Step 3: Connect to Wi-Fi via Setup Hotspot (Zero UART)
1. ~30 seconds after the first boot, the camera finishes PTZ auto-calibration and broadcasts an open Wi-Fi setup hotspot named **`CCTV-Setup-XXXX`** (last 4 hex digits of its Wi-Fi MAC).
2. Join `CCTV-Setup-XXXX` from your phone or laptop and open **`http://192.168.4.1/setup`** (captive portal pops up automatically on most phones).
3. Select your isolated camera Wi-Fi network, enter the passphrase, and save. The camera switches to station mode and joins your LAN.
4. Open **`https://<camera-ip>/`** (or `https://cctv-xxxx.local/`), set a password under **Settings → Password**, and optionally download `/ca.crt` to trust the camera's unique self-generated Root CA.

---

## 3. Alternative Flash & Bring-Up Methods

### Method B: Manual U-Boot UART Flash (`115200 8N1`)
Press **`E`** during the U-Boot countdown with `uImage.fh8833v100` and `rootfs.openipc-fuss-fh8632v2.squashfs` on FAT32 microSD partition 1:
```text
sf probe 0
fatload mmc 0 0xA1000000 uImage.fh8833v100
sf erase 0x60000 0x200000
sf write 0xA1000000 0x60000 0x200000

fatload mmc 0 0xA1000000 rootfs.openipc-fuss-fh8632v2.squashfs
sf erase 0x260000 0x400000
sf write 0xA1000000 0x260000 0x400000

sf erase 0x660000 0x180000

setenv bootdelay 1
setenv sensor mis2008_mipi
setenv bootcmd 'sf probe 0; sf read 0xA1000000 0x60000 0x200000; bootm 0xA1000000'
setenv bootargs 'console=ttyS0,115200 mem=36M root=/dev/mtdblock4 rootfstype=squashfs ro init=/init mtdparts=spi_flash:64k(bootstrap),64k(uboot-env),256k(uboot),2048k(kernel),4096k(rootfs),1536k(rootfs_data),64k(mfc),64k(conf)'
saveenv
reset
```

### Method C: Zero-Flash microSD RAM-Boot (For Development)
Two zero-flash options are included so you can test new kernels and rootfs builds without touching SPI NOR:
- **FAT32 initramfs boot:** Run `sd_init/build_sd_initrd.sh` to build `initrd.fh8833v100` (packing static `sd_init/sd_init.c`) and `overlay.ext2`, place them alongside `uImage.fh8833v100` and `rootfs.openipc-fuss-fh8632v2.squashfs` under `/openipc_fuss/` on FAT32 partition 1, and boot via U-Boot `bootm <uImage_addr> <initrd_addr>`.
- **Direct ext2 partition 2 boot:** Write `rootfs.openipc-fuss-fh8632v2.ext2` (built by `scripts/build_openipc_image.sh`) to microSD partition 2 and boot `uImage.fh8833v100` with `root=/dev/mmcblk0p2 rootfstype=ext2 rw rootwait init=/sbin/init` (see `sd_boot_kit/boot_uboot_commands.txt`).

---

## 4. Verified Live Performance & Streams

| Metric / Endpoint | Verified Live Result |
|---|---|
| **HD RTSP** | `rtsp://<ip>:554/stream=0` — `1920×1080 @ 20 fps` H.264 + `8 kHz` PCMU audio (`0` lost frames) |
| **SD RTSP** | `rtsp://<ip>:554/stream=1` — `640×360 @ 15 fps` H.264 |
| **Web UI & Live MSE** | `https://<ip>/` (ECDSA P-256 TLS `:443`, WSS fMP4 HD/SD + audio, 16:9 stage) |
| **Snapshot** | `https://<ip>/api/snapshot.jpg` (`1920×1080`, `~66–340 KB`, `1 MiB` buffer, neutral true-color RGB) |
| **ONVIF / API Docs** | `http://<ip>/onvif/device_service`, `https://<ip>/docs`, `https://<ip>/openapi.json` |
| **RAM Headroom** | `~23.3 – 24.0 MiB` free / `32 MiB` Linux usable (`~75%` free) |
| **Flash Headroom** | `mtd3` kernel: `+300 KiB` free · `mtd4` SquashFS: `+376 KiB` free (`3,720 KiB` used) · `mtd5` JFFS2: `~1.3 MiB` free |
| **Hardware Watchdog** | `armed, 60 s timeout, fed every 5 s` (`fh_wdt.0`, verified stable past `37 min+` uptime) |

> **Hardware Note (Warm Reboot & `SSV6006C`):** This PCB revision wires `SSV6006C` directly to 3.3 V with no Wi-Fi power-cycle GPIO (`port_wifi_pwr=255`). If `wlan0` does not re-enumerate after a software-only warm `reboot`, unplug and replug USB power once to cold-reset the `SSV6006C` Wi-Fi chip.

---

## 5. Repository Map

| Path | Description |
|---|---|
| [`release/v1.0/`](release/v1.0/) | Ready-to-flash sanitized binaries (`one_fh8632.bin`, `uImage.fh8833v100`, `rootfs.openipc-fuss-fh8632v2.squashfs`, `SHA256SUMS.txt`) |
| [`docs/ARCHITECTURE_AND_HANDOVER.md`](docs/ARCHITECTURE_AND_HANDOVER.md) | **Complete engineering handover guide** (SoC/DDR/flash maps, ISP v1 registers, services, rebuild-from-scratch & unbricking runbooks) |
| [`docs/LESSONS_LEARNED.md`](docs/LESSONS_LEARNED.md) | **13 deep-dive real-silicon lessons learned** (symptom → root cause → exact fix for every trap encountered) |
| [`docs/ONE_FH8632_BIN_SPEC.md`](docs/ONE_FH8632_BIN_SPEC.md) | Byte-level specification of stock U-Boot `auto_update_fw` & `mtd1` CRC32 format |
| [`SECURITY_AUDIT.md`](SECURITY_AUDIT.md) | Stock Xiaoyi security audit + OpenIPC/Fuss-Cam v1.0 threat model & hardening checklist |
| [`SECURITY.md`](SECURITY.md) | CERT/CC-aligned Coordinated Vulnerability Disclosure (CVD) policy & supported versions |
| [`isp_fh8632v1/`](isp_fh8632v1/) | Clean-room `GPL-3.0-only` FH8632V2 ISP v1 engine (`libisp_fh8632v1.c`, `libmipi_fh8632v1.c`, `libispcore_stub.c`, `Makefile`) |
| [`sensor_mis2008/`](sensor_mis2008/) | Clean-room `GPL-3.0-only` `MIS2008` `1080p@20` MIPI sensor driver (`mis2008_mipi.c`, `mis2008_mipi.h`, `mis2008_mipi_param.c`, `Makefile`) |
| [`fuss_adapter/`](fuss_adapter/) | FH8632V2 PTZ/GPIO/PWM backend (`fh8632_hw.c`, `fh8632_ctl.c`, `test_fh8632_hw.c`), Fuss-Cam staging patcher (`apply_fh8632_patch.py`), and cross-builder (`build_fuss_fh8632.sh`) |
| [`wpa_fh8632/`](wpa_fh8632/) | AP-capable `wpa_supplicant 2.12` + `libnl-tiny` cross-builder with Linux `3.0.8` `nl80211` AP patches |
| [`patches/linux/`](patches/linux/) | Exact `GPL-2.0-only` patches & `.config` against `OpenIPC/linux` branch `fullhan-fh8852v100` (`8a26d2e4`): `XM25QH64C`, `30 MHz` UART, AP `cfg80211`/`mac80211` `sinfo` Oops fix, GCC 13/15 compat |
| [`patches/ssv6x5x/`](patches/ssv6x5x/) | Exact patch against `paolosabatino/ssv6x5x` (`a3e896f`) for `SSV6006C` USB on Linux `3.0.8` |
| [`rootfs_overlay/`](rootfs_overlay/) | Board init scripts (`S34fh8632_hw`, `S35modules`, `S99*`), `load_fullhan`, `majestic.yaml`, `modules`, `sysctl.conf` |
| [`sd_init/`](sd_init/) | Zero-flash microSD RAM-boot initramfs helper (`sd_init.c`, `build_sd_initrd.sh`) |
| [`scripts/`](scripts/) | Reproducible image builders (`build_openipc_image.sh`, `build_one_fh8632.py`, `rebuild_kernel_fh8852v100.sh`, `patch_isp_fh8632v1.py`, `verify_all_offline.sh`) |
| [`LICENSE`](LICENSE), [`LICENSES/`](LICENSES/) & [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) | Multi-license notice (`MIT`, `GPL-2.0-only`, `GPL-3.0-only`, `LGPL-2.1-only`, `BSD-3-Clause`, `Apache-2.0`), verbatim license texts, and complete upstream provenance |

---

## Unified CCTV System Framework (`UDCP v1`), Fuss-Cam 3-Step Onboarding & Factory Reset

- **Unified Cloud Control (`UDCP v1`):** `S99fusslink` runs `cctv-fusslink --device-class camera --platform fh8632v2 --events-file /run/fusslink/events.jsonl` (disabled by default for air-gap privacy), advertising `device_caps` (`proto: "udcp/1"`) to **[`https://fuss-cam.us`](https://fuss-cam.us)** (Web PWA & `fuss-cam-mobile` Android/iOS) for remote **PTZ + Presets**, **White LED / Floodlight**, **IR Night Mode**, **Snapshot**, **Reboot**, **Factory Reset** (`confirm: "RESET"`), and live `cam_event` push.
- **3-Step Password-First Fuss-Cam Onboarding:** `/api/fusscam` returns HTTP `403` until a local admin password is set under **System → Password**; the Web UI displays an explicit password banner (`#fc_pw_banner`) and 3-step guide customized for `SD 640×360` / `HD 1920×1080` streams.
- **Factory Reset Helper (`rootfs_overlay/usr/sbin/cctv-factory-reset`):** Cleanly stops `/etc/init.d/S99fusslink`, scrubs `/mnt/persist/cctv` and `/run/fusslink`, runs `sync`, and supports `--delayed` reboot.
- **Portable Offline Build & 8-Stage Verification:** `fuss_adapter/build_fuss_fh8632.sh`, `scripts/build_openipc_image.sh`, and `scripts/verify_all_offline.sh` auto-detect `REPO_ROOT` and `FUSS_REPO` (`/mnt/c/cctv-1-fuss-cam`) and pass all 8 offline ARMv6KZ QEMU + ASan verification stages with zero errors. See [`C:\cctv-framework`](file:///C:/cctv-framework/README.md) for the cross-device spec.
