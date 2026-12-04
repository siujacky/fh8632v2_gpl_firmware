# Third-Party Notices & Upstream Provenance

This repository combines original MIT-licensed components with upstream open-source projects (`GPL-2.0-only`, `GPL-3.0-only`, `GPL-3.0-or-later`, `LGPL-2.1-only`, `BSD-3-Clause`, `Apache-2.0`, `MIT`) and generic hardware-enablement binaries required by the Fullhan `FH8632V2` SoC.

Full verbatim license texts are included under [`LICENSES/`](LICENSES/).

---

## 1. Open-Source Components

| Component | Upstream Repository / Source | Pinned Revision / Version | License | How Used |
|---|---|---|---|---|
| **OpenIPC Linux Kernel (`fullhan-fh8852v100`)** | `https://github.com/OpenIPC/linux.git` (branch `fullhan-fh8852v100`) | `8a26d2e4` (`Linux 3.0.8`) | `GPL-2.0-only` | Kernel `uImage.fh8833v100` (`mtd3`), `cfg80211.ko`, `mac80211.ko`; patched via `patches/linux/` (`0001` `XM25QH64C` `0x204017` SPI NOR + `30 MHz` FH8833 UART clock, `0002` AP `station_info` Oops fix, `0010–0014` GCC 8/12/13/15 build compatibility) |
| **OpenIPC `openfullhan` Sensor & ISP Headers** | `https://github.com/OpenIPC/openfullhan.git` | `fh8852v100` SDK headers & sensor framework | `GPL-3.0-only` | Build-time ISP/MIPI/sensor headers and common sensor helpers (`sensor_ops.c`, `sensor_api.c`, `clock_ops.c`) used by `isp_fh8632v1/` and `sensor_mis2008/` (both retain `GPL-3.0-only`) |
| **SSV6006C USB Wi-Fi Driver** | `https://github.com/paolosabatino/ssv6x5x.git` | `a3e896f` | `GPL-3.0-or-later` / `Dual BSD/GPL` / `GPL-2.0` / `ISC` | Out-of-tree `ssv6x5x.ko` + `ssv6x5x-sw.bin` for iComm-semi `SSV6006C` (`8065:6000`); patched via `patches/ssv6x5x/0001-fh8632v2-linux-3.0.8-usb-ssv6006c.patch` for Linux `3.0.8`, AP→STA DTIM/beacon cleanup, and safe USB reboot/unload handling |
| **OpenIPC RootFS Base (`fh8833v100`)** | `https://github.com/OpenIPC/firmware` | `fh8833v100` (`nightly-20261203-c53672f`, Buildroot `2024.02.10`) | `MIT` (musl, Dropbear), `GPL-2.0-only` (BusyBox, `load_fullhan`), `Zlib` | Base Linux rootfs (`musl` `libc.so`, BusyBox, Dropbear `2022.82` SSH, `/init` JFFS2 overlayfs, `load_fullhan` adapted in `rootfs_overlay/usr/bin/load_fullhan`) |
| **Fuss-Cam `v0.10-fuss` Stack** | `https://github.com/siujacky/Swann-EVO-3k-PT-Cam-GPL-Firmware` | `v0.10` | `MIT` | `onvifd` (Web UI, ONVIF, PTZ, Swagger, Watchdog, Setup DHCP/DNS), `cctv-mediad` (MSE fMP4 / PCMU audio), `cctv-tlsd` (HTTPS/WSS `:443`), `cctv-fusslink`, `cctv-wpa`; adapted on a staged copy via `fuss_adapter/apply_fh8632_patch.py` |
| **`wpa_supplicant` 2.12** | `https://w1.fi/releases/wpa_supplicant-2.12.tar.gz` | `2.12` (SHA-256 `08e23937e16d0155e55cab2b51f51fbe10d80a1aa91c4e15442645059b737ef6`) | `BSD-3-Clause` | Cross-compiled for ARMv6KZ musl with `CONFIG_AP=y` + `CONFIG_DRIVER_NL80211=y` + 3 inline patches in `wpa_fh8632/build_wpa_fh8632.sh`: (1) `drop_unicast_ip_in_l2_multicast = false`, (2) pre-3.4 `NL80211_CMD_UNEXPECTED_FRAME` (`spurious_class3`) tolerance, (3) pre-3.2 `NL80211_CMD_REGISTER_BEACONS` tolerance |
| **`libnl-tiny`** | `https://git.openwrt.org/project/libnl-tiny.git` | `40493a655d8caa2ccf5206dde1e733abe2920432` (tar SHA-256 `baf2ff249c335dc168961b500981a7aa88f53d7dafe26ee50d31b143721d2af1`) | `LGPL-2.1-only` | Statically linked into `wpa_supplicant 2.12` for `nl80211` netlink control |
| **mbedTLS** | `https://github.com/Mbed-TLS/mbedtls` | `3.6.3` LTS | `Apache-2.0` OR `GPL-2.0-or-later` | Statically linked into `cctv-tlsd` and `cctv-fusslink` for ECDSA P-256 CA/leaf TLS 1.2/1.3 |

---

## 2. Original & Derived Source Components in This Repository

- **`isp_fh8632v1/` (`GPL-3.0-only`):** Clean-room FH8632V2 ISP v1 userspace engine (`libisp_fh8632v1.c`, `libmipi_fh8632v1.c`, `libispcore_stub.c`, `Makefile`) implementing hardware BLC, `AWB0`-metered `U28.4` Auto-Exposure, `GRBG` Grey-World AWB (`Tab_FmtCc2Ch`), 160-node IEC 61966-2-1 sRGB 2.2 Gamma LUT, and YNR 2D denoise against `OpenIPC/openfullhan` headers.
- **`sensor_mis2008/` (`GPL-3.0-only`):** Clean-room `MIS2008` `1920×1080@20fps` 2-lane MIPI CSI-2 sensor library (`mis2008_mipi.c`, `mis2008_mipi.h`, `mis2008_mipi_param.c`, `Makefile`) matching OpenIPC's `104`-byte `isp_sensor_if` ABI and derived from `OpenIPC/openfullhan` sensor tables.
- **`fuss_adapter/` (`MIT`):** FH8632V2 PTZ stepper/GPIO/PWM hardware backend (`fh8632_hw.c`, `fh8632_hw.h`), CLI (`fh8632_ctl.c`), ASan/UBSan & QEMU unit tests (`test_fh8632_hw.c`), and Fuss-Cam staging adapter (`apply_fh8632_patch.py`, `build_fuss_fh8632.sh`).
- **`rootfs_overlay/` (`MIT`, except `usr/bin/load_fullhan` `GPL-2.0-only`):** Board init scripts (`S34fh8632_hw`, `S35modules`, `S99*`), `load_fullhan`, `majestic.yaml`, `modules`, `sysctl.conf`.
- **`sd_init/` (`MIT`) & `scripts/` (`MIT`):** Zero-flash microSD RAM-boot initramfs (`sd_init.c`, `build_sd_initrd.sh`), reproducible rootfs builder (`build_openipc_image.sh`), kernel builder (`rebuild_kernel_fh8852v100.sh`), `one_fh8632.bin` builder/auditor (`build_one_fh8632.py`), `isp.ko` ABI adapter (`patch_isp_fh8632v1.py`), and offline test suite (`verify_all_offline.sh`).

---

## 3. Proprietary / Hardware Enablement Binaries (Bundled Only in Prebuilt `release/v1.0/` Images)

No proprietary binaries are checked into source directories. To provide a turnkey, zero-UART bootable flash image under `release/v1.0/` (`one_fh8632.bin` and `rootfs.openipc-fuss-fh8632v2.squashfs`), the prebuilt images include the following hardware-enablement and media binaries required by the `FH8632V2` SoC:

1. **OpenIPC `majestic` Media Streamer (Proprietary / Source-Available, OpenIPC):** Prebuilt ARMv6KZ H.264/JPEG/RTSP streamer (`https://github.com/OpenIPC/majestic`) sourced from the OpenIPC `fh8833v100` rootfs (`nightly-20261203-c53672f`). Not MIT/GPL; redistributed unmodified for non-commercial OpenIPC camera use subject to OpenIPC's upstream terms.
2. **Stock Generic `mtd0` DDR Bootstrap (`2BL*OABD`) & `mtd2` U-Boot `2010.06` (`GPL-2.0+` binary from stock flash):** Generic bootloader stages from stock Xiaoyi `FH8632V2` firmware (verified 0 unit-specific MACs, serials, UIDs, or secrets). In `one_fh8632.bin`, ONLY the 4-byte UTC timestamp at `mtd0+0x08` is updated so stock U-Boot's `auto_update_fw` flashes cleanly without looping; `mtd2` is unmodified. Note: Xiaoyi has not published source tarballs for its stock `U-Boot 2010.06` binary; builders who prefer to use their own device's extracted `mtd0`/`mtd2` can assemble `one_fh8632.bin` directly via `scripts/build_one_fh8632.py build --mtd0 ... --mtd2 ...`.
3. **Fullhan ARC DSP Firmware (`rtthread_arc_FH8632.bin`):** Proprietary RT-Thread firmware loaded into the on-die ARC coprocessor (`0xA3F00000`) to drive the MIPI/VPU/H.264/audio hardware pipeline.
4. **Fullhan Media Kernel Modules & Userspace Libraries:**
   - `vmm.ko`, `rtvbus.ko`, `media_process.ko`, `vpu.ko`, `enc.ko`, `jpeg.ko`, `vbus_ac.ko` and companion userspace libraries (`libvmm.so`, `libdsp.so`, etc.) from OpenIPC's `fh8833v100` rootfs, with 3 deterministic ARM `MOV` instructions patched in `rtvbus.ko` by `scripts/build_openipc_image.sh` for FH8833 PMU IRQ offsets (`0x1e4`/`0x1f0`/`0x1e8`).
   - `isp_fh8632v1.ko` (installed as `/lib/modules/3.0.8/fullhan/isp.ko`): Fullhan `FH8632_IPC_V1.1` ISP v1 kernel module sourced from stock Xiaoyi `mtd4` (`/home/base/ko/isp.ko`), with its `__versions` section stripped and `.modinfo` `vermagic` normalized via `scripts/patch_isp_fh8632v1.py` so it matches OpenIPC Linux `3.0.8` (`CONFIG_MODVERSIONS=n`).
5. **iComm-semi `SSV6006C` Radio Firmware & Calibration:**
   - `ssv6x5x-sw.bin` from `paolosabatino/ssv6x5x` (downloaded over USB to the SSV6006C radio at probe time).
   - `ssv6x5x-wifi.cfg` (RF calibration template from stock flash with 5 vendor-only keys stripped) and optional `etc/sensors/stock_2292/sensor_isp*_attr.hex` reference tables.

**Zero Xiaoyi cloud, P2P, telemetry, or vendor application binaries** (`cloud`, `p2p_tnp`, `rmm`, `mp4record`, `dispatch`, `watch_process`, `ipc_multicast`, `oss`, `tserver`, `fserver`, `inetd`) exist anywhere in this repository or its release images (enforced by a build-time gate in `scripts/build_openipc_image.sh`).
