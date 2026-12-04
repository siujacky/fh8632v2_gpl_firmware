# Third-Party Notices & Upstream Provenance

This repository combines original clean-room MIT-licensed components with upstream open-source projects (GPL-2.0, LGPL-2.1, BSD-3-Clause, Apache-2.0, MIT) and generic hardware enablement firmware required by the Fullhan `FH8632V2` SoC.

## Open-Source Components

| Component | Upstream Repository / Source | Pinned Revision / Version | License | How Used |
|---|---|---|---|---|
| **OpenIPC Linux Kernel (`fh885x-v100`)** | `https://github.com/OpenIPC/linux.git` | `8a26d2e4` (`Linux 3.0.8`) | GPL-2.0 | Kernel `uImage.fh8833v100` (`mtd3`), `cfg80211.ko`, `mac80211.ko`; patched via `patches/linux/` (`XM25QH64C` `0x204017` SPI NOR + `30 MHz` FH8833 UART clock + GCC 13 compat) |
| **SSV6006C USB Wi-Fi Driver** | `https://github.com/paolosabatino/ssv6x5x.git` | `a3e896f` | GPL-2.0 / ISC | Out-of-tree `ssv6x5x.ko` + `ssv6x5x-sw.bin` for iComm-semi `SSV6006C` (`8065:6000`); patched via `patches/ssv6x5x/` for Linux `3.0.8` |
| **OpenIPC RootFS Base (`fh8833v100`)** | `https://github.com/OpenIPC/firmware` | `fh8833v100` (`musl`, BusyBox, Dropbear, `majestic`) | MIT / GPL-2.0 / BSD | Base rootfs (`libc.so`, BusyBox, Dropbear SSH, `/init` JFFS2 overlayfs, `majestic` RTSP/H.264/JPEG streamer) |
| **Fuss-Cam v0.10-fuss Stack** | `siujacky/Swann-EVO-3k-PT-Cam-GPL-Firmware` (`cctv-1-fuss-cam`) | `v0.10` | MIT | `onvifd` (Web UI, ONVIF, PTZ, Swagger, Watchdog, Setup DHCP/DNS), `cctv-mediad` (MSE fMP4 / PCMU audio), `cctv-tlsd` (HTTPS/WSS `:443`), `cctv-fusslink`, `cctv-wpa`; adapted cleanly via `fuss_adapter/apply_fh8632_patch.py` |
| **`wpa_supplicant` 2.12** | `https://w1.fi/releases/wpa_supplicant-2.12.tar.gz` | `2.12` (SHA-256 `08e23937e16d0155e55cab2b51f51fbe10d80a1aa91c4e15442645059b737ef6`) | BSD-3-Clause | Cross-compiled for ARMv6KZ musl with `CONFIG_AP=y` + `CONFIG_DRIVER_NL80211=y` + pre-3.4 kernel `NL80211_CMD_UNEXPECTED_FRAME` tolerance (`wpa_fh8632/build_wpa_fh8632.sh`) |
| **`libnl-tiny`** | `https://git.openwrt.org/project/libnl-tiny.git` | `40493a655d8caa2ccf5206dde1e733abe2920432` (tar SHA-256 `baf2ff249c335dc168961b500981a7aa88f53d7dafe26ee50d31b143721d2af1`) | LGPL-2.1 | Statically linked into `wpa_supplicant 2.12` for `nl80211` control |
| **mbedTLS** | `https://github.com/Mbed-TLS/mbedtls` | `3.6.3` LTS | Apache-2.0 OR GPL-2.0 | Statically linked into `cctv-tlsd` and `cctv-fusslink` for ECDSA P-256 CA/leaf TLS 1.2/1.3 |

## Original Clean-Room Components (MIT)

- **`isp_fh8632v1/`** (`libisp_fh8632v1.c`, `libmipi_fh8632v1.c`, `libispcore_stub.c`): Clean-room FH8632V2 ISP v1 userspace engine implementing hardware BLC, `AWB0`-metered `U28.4` Auto-Exposure, `GRBG` Grey-World Auto White Balance (`Tab_FmtCc2Ch`), 160-node IEC 61966-2-1 sRGB 2.2 Gamma LUT, and YNR 2D denoise.
- **`sensor_mis2008/`** (`mis2008_mipi.c`, `mis2008_mipi.h`, `mis2008_mipi_param.c`): Clean-room `MIS2008` `1920×1080@20fps` 2-lane MIPI CSI-2 sensor library matching the OpenIPC `isp_sensor_if` ABI (`104`-byte struct).
- **`fuss_adapter/`**: FH8632V2 PTZ stepper/GPIO/PWM hardware backend (`fh8632_hw.c`), CLI (`fh8632_ctl.c`), unit test suite (`test_fh8632_hw.c`), and idempotent Fuss-Cam source/UI patcher (`apply_fh8632_patch.py`).
- **`rootfs_overlay/`**, **`sd_init/`**, **`scripts/`**: Board init scripts (`S34fh8632_hw`, `S35modules`, `S99*`), `load_fullhan`, `majestic.yaml`, `build_openipc_image.sh`, `build_one_fh8632.py`, and `verify_all_offline.sh`.

## Hardware Enablement Binaries (Bundled Only in Prebuilt `release/v1.0/` Images)

To produce a turnkey, zero-UART bootable flash image (`release/v1.0/one_fh8632.bin` and `release/v1.0/rootfs.openipc-fuss-fh8632v2.squashfs`), the following generic hardware-enablement binaries are required by the FH8632V2 SoC:

1. **Generic `mtd0` DDR Bootstrap (`2BL*OABD`) & `mtd2` U-Boot `2010.06`:** Generic bootloader stages identical across stock Xiaoyi FH8632V2 units (verified 0 unit-specific MACs, serials, UIDs, or secrets).
2. **Fullhan ARC DSP Firmware (`rtthread_arc_FH8632.bin`):** Required by the on-die ARC coprocessor for MIPI/VPU/H.264/audio hardware pipeline orchestration.
3. **Fullhan Media Kernel Modules (`vmm.ko`, `rtvbus.ko`, `media_process.ko`, `isp.ko` v1, `vpu.ko`, `enc.ko`, `jpeg.ko`, `vbus_ac.ko`):** Proprietary Fullhan OSDRV media kernel modules sourced from the OpenIPC `fh8833v100` rootfs (with `isp_fh8632v1.ko` matching ISP v1 MMIO `0xE8400000`/`0xE8500000` and 3 deterministic ARM instruction fixes in `rtvbus.ko` for FH8833 PMU IRQ offsets `0x1e4`/`0x1f0`/`0x1e8`).
4. **iComm-semi `SSV6006C` Radio Firmware (`ssv6x5x-sw.bin`):** Downloaded over USB to the SSV6006C Wi-Fi chip at driver probe time.

**Zero Xiaoyi cloud, P2P, telemetry, or vendor application binaries** (`cloud`, `p2p_tnp`, `rmm`, `mp4record`, `dispatch`, `watch_process`, `ipc_multicast`, `tserver`, `fserver`) exist anywhere in this repository or its release images.
