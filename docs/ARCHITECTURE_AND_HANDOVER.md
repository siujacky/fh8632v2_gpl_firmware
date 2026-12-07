# Architecture & Engineering Handover — Xiaoyi FH8632V2 OpenIPC + Fuss-Cam v1.0

This handover guide provides everything an engineer or AI agent needs to understand, maintain, rebuild, customize, flash, or unbrick the **Xiaoyi Fullhan FH8632V2** OpenIPC + Fuss-Cam firmware without reverse-engineering from scratch.

---

## 1. Hardware Platform Reference

| Subsystem | Exact Hardware / Specification |
|---|---|
| **SoC** | Fullhan `FH8632V2` (`plat_id = 0x46488302`, compatible with `MACH_FH8833`), ARM1176JZF-S (`ARMv6KZ`, soft-float EABI5, VFPv2, `479 BogoMIPS`) |
| **RAM** | `64 MiB` (`512 Mbit`) DDR2 (`0xA0000000 – 0xA3FFFFFF`) |
| **SPI NOR Flash** | XMC `XM25QH64C` (`8 MiB`, JEDEC `0x204017`, `128 × 64 KiB` erase blocks) |
| **Image Sensor** | `MIS2008` (`1920×1080 @ 20 fps`, `3200×1125` total frame at 20 fps, `GRBG` Bayer `bayer=1`, 2-lane MIPI CSI-2, `i2c-0` address `0x30`, reset on `GPIO13`) |
| **ISP Pipeline** | Fullhan **ISP v1** (`ISPP @ 0xE8400000` IRQ 7, `ISPF @ 0xE8500000` IRQ 8) — *not* ISP v2 (`0xEA000000`) |
| **Wi-Fi** | iComm-semi `SSV6006C` internal USB (`idVendor=8065`, `idProduct=6000`, `ehci`/`fh_otg` port 1, MAC stored in chip eFuse) |
| **PTZ Motors** | **Dual independent 4-phase unipolar steppers (`hw_ver[8]=='1'`):** Pan (`3680` half-steps) driven by `/dev/fh_pwm` (`PWM1[2]/PWM2[1]/PWM4[1]/PWM5[1]`, `mask=0x36`, 8 half-steps/cycle, `1250 us`/step = `10 ms` period, 37.5% duty, 90° phase steps); Tilt (`1040` half-steps) driven by 4-GPIO 8-phase half-step wave (`GPIO46/41/34/17`, `{0x9,0x1,0x3,0x2,0x6,0x4,0xc,0x8}`, `1180 us` UP / `1150 us` DOWN, coils de-energized to `0` on stop). Default home matches stock `hw_ver` (`def_x=55%` = `-0.10`, `def_y=10%` = `-0.80` level horizon). `GPIO61` is speaker PA enable (`port_audio_enable=61`). |
| **Hardware Watchdog** | Synopsys DesignWare `fh_wdt.0` (`1 MHz` `wdt_clk`, `2.1 s` HW timer, `60 s` userspace heartbeat, `/dev/watchdog` `misc 10, 130`, symlinked to `/dev/watchdog0`) |
| **UART Console** | `ttyS0` (`MMIO 0xF0700000`, IRQ 30, `30 MHz` UART clock, **`115200 8N1`**, 3.3 V TTL); stock U-Boot interrupt key: **`E`** |
| **microSD Slot** | `FH_MMC: 0` (`mmcblk0`, FAT32 partition 1 monitored on boot by stock U-Boot `auto_update_fw` for `one_fh8632.bin`) |

---

## 2. Boot Chain & Memory Architecture

```mermaid
flowchart TD
    BROM["Fullhan Mask BootROM"] --> M0["mtd0 @ 0x000000 (64 KiB)\n2BL*OABD DDR Training + Boot Table\n(+0x08 UTC timestamp = 0x6B132E86)"]
    M0 --> M2["mtd2 @ 0x020000 (256 KiB)\nStock U-Boot 2010.06 (TEXT_BASE 0xA0800000)"]
    M2 --> AUTO{"auto_update_fw\nSD /one_fh8632.bin?\n+0x08 != SPI NOR?"}
    AUTO -- "Different" --> FLASH["sf erase 0 7E0000\nsf write a1000000 0 7E0000\nreset (mtd6/mtd7 preserved!)"]
    AUTO -- "Missing or Same" --> ENV["Load mtd1 @ 0x010000 (64 KiB)\nValid 0xFFFC CRC32 env"]
    ENV --> KERN["mtd3 @ 0x060000 (2048 KiB)\nOpenIPC Linux 3.0.8 (XM25QH64C + 30 MHz UART)"]
    KERN --> INIT["mtd4 @ 0x260000 (4096 KiB) SquashFS\nOpenIPC /init -> JFFS2 mtd5 @ /overlay -> overlayfs pivot_root"]
    INIT --> S34["S34fh8632_hw\nlo up, /dev/watchdog0->watchdog,\nPTZ pinmux, /mnt/persist/cctv"]
    S34 --> S35["S35modules\ncfg80211 -> mac80211 -> ssv6x5x (wlan0)"]
    S35 --> S70["S70vendor -> load_fullhan\nvmm -> GPIO13=0 -> rtvbus (ARC) -> GPIO13=1\n-> media_process, isp(v1), vpu, enc, jpeg, vbus_ac"]
    S70 --> S95["S95majestic\nSENSOR=mis2008_mipi -> libisp.so (clean-room ISP v1)\n1080p@20 + 360p@15 H.264 + 8kHz PCMU (:554 RTSP, :8080 JPEG)"]
    S95 --> S99["Fuss-Cam v0.10-fuss Stack\nS99network (wpa_supplicant 2.12 STA/AP)\nS99onvifd (:80 UI/ONVIF/PTZ/WDT/Setup DHCP+DNS)\nS99mediad (:8081 WSS fMP4/PCMU)\nS99tlsd (:443 ECDSA P-256 HTTPS+WSS)\nS99fusslink (air-gapped until enabled=1)"]
```

### 64 MiB DDR Memory Map (`0xA0000000 – 0xA3FFFFFF`)

| Region | Physical Address | Size | Owner |
|---|---|---|---|
| Linux Kernel & Userspace | `0xA0000000 – 0xA23FFFFF` | `36,864 KiB` (`36 MiB`) | `mem=36M` (`~24 MiB` free at runtime) |
| Fullhan VMM / MMZ Media Pool | `0xA2400000 – 0xA3EEFFFF` | `27,584 KiB` (`26.94 MiB`) | `vmm.ko` (ISP/VPU/H.264/JPEG DMA buffers) |
| ARM ↔ ARC VBus Ring Buffer | `0xA3EF0000 – 0xA3EFFFFF` | `64 KiB` | `rtvbus.ko` (`ra=0xa3ef0000 rs=65536`) |
| ARC Coprocessor RT-Thread | `0xA3F00000 – 0xA3FFFFFF` | `1,024 KiB` (`1 MiB`) | `rtthread_arc_FH8632.bin` (`fa=0xa3f00000`) |

### 8 MiB SPI NOR Partition Table (Stock Xiaoyi vs OpenIPC + Fuss-Cam)

| MTD | Offset | Stock Xiaoyi | OpenIPC + Fuss-Cam v1.0 | Notes |
|---|---|---|---|---|
| `mtd0` | `0x000000` | `64 KiB` `bootstrap` | `64 KiB` `bootstrap` | Generic `2BL*OABD`; `+0x08` UTC bumped in `one_fh8632.bin` |
| `mtd1` | `0x010000` | `64 KiB` `uboot-env` | `64 KiB` `uboot-env` | Clean OpenIPC env + valid `0xFFFC` CRC32 |
| `mtd2` | `0x020000` | `256 KiB` `uboot` | `256 KiB` `uboot` | Untouched stock `U-Boot 2010.06` |
| `mtd3` | `0x060000` | `2,816 KiB` `kernel` | **`2,048 KiB` `kernel`** | `uImage.fh8833v100` (`1,747 KiB`, **`+300 KiB` free**) |
| `mtd4` | `0x260000` | `3,328 KiB` `home` | **`4,096 KiB` `rootfs`** | XZ SquashFS (`3,720 KiB`, **`+376 KiB` free**) |
| `mtd5` | `0x660000` | `1,536 KiB` `backup` | **`1,536 KiB` `rootfs_data`** | Clean JFFS2 `/overlay` (`~1.3 MiB` free for `/mnt/persist/cctv`) |
| `mtd6` | `0x7E0000` | `64 KiB` `mfc` | `64 KiB` `mfc` | **Protected / untouched** |
| `mtd7` | `0x7F0000` | `64 KiB` `conf` | `64 KiB` `conf` | **Protected / untouched** |

---

## 3. Subsystem Deep Dives

### 3.1 Clean-Room FH8632V2 ISP v1 Engine (`isp_fh8632v1/`)
Replaces OpenIPC's incompatible ISP v2 blobs while exposing the full `API_ISP_*` ABI required by `majestic`:
- **`ISPP` (`0xE8400000`):** Hardware Black-Level Clamp (`ISPP+0x094 = 0x00100010`, `ISPP+0x098 = 0x00100010`).
- **`ISPF` (`0xE8500000`):**
  - Pipeline control: `ISPF+0x610 = 0x06FFA028` (bit 8 = `0`; enables WB + CCM + RGB Gamma + YNR 2D denoise).
  - **`GRBG` Bayer WB gains (`Tab_FmtCc2Ch`):** `ISPF+0x638 = (R_gain << 16) | Gr_gain`, `ISPF+0x63C = (Gb_gain << 16) | B_gain` (Grey-World AWB computed from `AWB0` hardware statistics).
  - **Auto-Exposure:** `AWB0`-metered luminance loop driving `MIS2008` `intt` (`U28.4` integration time, max `1110` lines) and `U10.6` sensor gain (`0x40..0x800`, `64 = 1×`, up to `32×`).
  - **sRGB 2.2 Gamma LUT:** 160-node IEC 61966-2-1 sRGB 2.2 curve programmed into `ISPF+0x9000..0x95FF`.
- **`libmipi_fh8632v1.c`:** Clean-room 2-lane MIPI CSI-2 D-PHY receiver configuration (`MIPI` MMIO).

### 3.2 `MIS2008` MIPI Sensor (`sensor_mis2008/`)
- Clean-room implementation (`mis2008_mipi.c`, `mis2008_mipi_param.c`, `Makefile`) matching OpenIPC's exact `104`-byte `isp_sensor_if` struct (`sensor_name="mis2008_mipi"`, `1920×1080 @ 20 fps`, `3200×1125` total, `bayer=1` GRBG, mirror/flip table `[1, 2, 0, 3]`, `i2c-0` `0x30`).
- Verified offline via `test_mis2008_abi` under `qemu-arm-static`.

### 3.3 `SSV6006C` USB Wi-Fi & AP Setup Mode (`patches/ssv6x5x/`, `wpa_fh8632/`)
- Kernel driver: `paolosabatino/ssv6x5x` (commit `a3e896f`) patched via `patches/ssv6x5x/0001-fh8632v2-linux-3.0.8-usb-ssv6006c.patch` for Linux `3.0.8` USB `fh_otg` (`idVendor=8065:6000`), including dual-VIF-safe AP → Station `bq4_dtim` / `ssv6xxx_beacon_release` teardown in `smac/dev.c` and a safe `reboot_notifier` / unload teardown in `hwif/usb/usb.c` & `smac/init.c`.
- Kernel wireless stack: `patches/linux/0002-fix-ap-new-station-uninitialized-sinfo-oops.patch` fixes an uninitialized `struct station_info` + missing `STATION_INFO_ASSOC_REQ_IES` guard in Linux `3.0.8` `mac80211`/`cfg80211` that otherwise triggered a kernel Oops on AP client join.
- `wpa_supplicant 2.12` + static `libnl-tiny` (`wpa_fh8632/build_wpa_fh8632.sh`) compiled for ARMv6KZ musl with `CONFIG_AP=y`, `CONFIG_DRIVER_NL80211=y`, `CONFIG_TLS=internal`, and three compatibility patches (`drop_unicast_ip_in_l2_multicast = false`, plus `spurious_class3` & `REGISTER_BEACONS` `-EOPNOTSUPP` tolerance on Linux `3.0.8`).
- `S99network` uses `ap_scan=2` and `ifconfig wlan0 down; sleep 1; ifconfig wlan0 0.0.0.0 up; sleep 1` on AP ↔ Station switches (**never** `rmmod ssv6x5x`).
- When `/mnt/persist/cctv/wpa.conf` is absent (fresh flash or factory reset), `S99network` broadcasts open hotspot **`CCTV-Setup-XXXX`** (`192.168.4.1/24`), and `onvifd` serves DHCP (`dhcpd_min.c`), captive-portal DNS (`dnscap_min.c`), and the Wi-Fi setup page (`http://192.168.4.1/setup`).
- **Warm-reboot hardware quirk:** This PCB revision wires `SSV6006C` directly to 3.3 V without a Wi-Fi power-cycle GPIO (`port_wifi_pwr=255`). If `wlan0` does not re-enumerate after a software-only warm `reboot`, unplug and replug USB power once to cold-reset `SSV6006C`.

### 3.4 Dual-Motor PTZ Stepper Backend (`fuss_adapter/fh8632_hw.c`)
- Pinmux configured early in `S34fh8632_hw` via `/proc/driver/pinctrl`:
  - **Pan (`/dev/stepper1`, `3680` half-steps):** `PWM1[2]` (`PAD22`), `PWM2[1]` (`PAD23`), `PWM4[1]` (`PAD28`), `PWM5[1]` (`PAD29`) driven via `/dev/fh_pwm` (`FH_IOCTL_SET_PWM_DUTY_CYCLE` + `FH_IOCTL_ENABLE_MUL_PWM` with `mask = 0x36`, 8 half-steps per electrical cycle, `>= 10 ms` period, 37.5% duty, quarter-period quadrature phases; always clears `GLOBAL_CTRL2` before programming so every move sees a clean `0 -> 0x36` rising edge).
  - **Tilt (`/dev/stepper0`, `1040` half-steps):** `GPIO46` (`PAD32`), `GPIO41` (`PAD26`), `GPIO34` (`PAD17`), `GPIO17` (`PAD18`) pre-exported LOW in `S34fh8632_hw` and stepped by a lightweight background `pthread` worker using stock `gpio_wave`'s exact 8-phase half-step table `{0x9, 0x1, 0x3, 0x2, 0x6, 0x4, 0xc, 0x8}` (`>= 1180 us` UP / `>= 1150 us` DOWN per stock `hw_ver[57:60]="115"` + `+30 us` gravity margin) with adaptive `CLOCK_MONOTONIC` pacing (supporting Linux `3.0.8` `CONFIG_HZ=100` without `CONFIG_HIGH_RES_TIMERS`) and immediate `(0, 0, 0, 0)` coil de-energization on stop or completion.
  - **Factory calibration defaults:** `CAL_US = 1250 us` (matching stock `hw_ver[47]='9'` `10 ms`/cycle = `4.60 s` Pan sweep) and default `home_pos = (-0.10, -0.80)` (matching stock `hw_ver[10:12]="55"` = `55%` Pan / `253` pulses and `hw_ver[9]='1'` = `10%` above bottom/level Tilt horizon; overridden if the user saves a custom Home).
  - **Conflict avoidance:** `GPIO61` (`port_audio_enable=61`) is left untouched for speaker PA control (`fh8632-ctl pa on|off`), and `FH8632_GPIO_BUTTON` is disabled (`255`, since the factory reset switch uses `/proc/driver/sadc`) so `onvifd` never polls `GPIO16`/`PAD22` (`PWM1[2]`) as an active-low reset button.
- `onvifd` owns PTZ auto-calibration (`/tmp/booted` sentinel signals no vendor app is present) and exposes ONVIF PTZ + Web UI controls + 8 presets + live telemetry in `/api/debug`.

### 3.5 Hardware Watchdog (`fh_wdt.0` + `onvifd`)
- Built-in Synopsys DesignWare WDT (`CONFIG_FH_WATCHDOG=y`) registers `/dev/watchdog`; `S34fh8632_hw` symlinks `/dev/watchdog0 -> /dev/watchdog`.
- `onvifd` sets `60 s` timeout (`WDIOC_SETTIMEOUT`), kicks every `5 s` (`WDIOC_KEEPALIVE`, including inside long PTZ calibration loops), and cleanly writes magic `'V'` only on intentional `SIGTERM`/`SIGINT` (`sigaction` without `SA_RESTART`) or reboot (crashes, hangs, `SIGKILL`, and RTSP starvation never write `'V'`).
- Monitors `majestic` RTSP (`127.0.0.1:554`) every 2 min; if video stays dead for 10 min, starves the watchdog for a self-healing hard reboot (capped at 3 consecutive resets via `/mnt/persist/cctv/wdt_resets`, cleared after 1 h of healthy streaming).

### 3.6 Network Services & Ports

| Port | Proto | Service | Privilege | Purpose |
|---|---|---|---|---|
| `443` | TCP | `cctv-tlsd` | `nobody` (`65534`) | Self-generated ECDSA P-256 HTTPS Web UI + WSS fMP4/PCMU proxy (`/ca.crt`) |
| `80` | TCP | `onvifd` | `root` (PTZ/WDT) | Local HTTP UI, ONVIF SOAP, REST API, `/docs` & `/openapi.json`, setup page (`192.168.4.1`) |
| `554` | TCP | `majestic` | `root` | RTSP `/stream=0` (`1920×1080@20` H.264 + 8 kHz PCMU) and `/stream=1` (`640×360@15`) |
| `8080` | TCP | `majestic` | `root` | Unauthenticated HTTP JPEG/MJPEG (`0.0.0.0:8080`, `unsafe: true`, used locally by `onvifd` at `127.0.0.1:8080/image.jpg`; set `webPort: 0` in `/etc/majestic.yaml` to disable) |
| `8081` | TCP | `cctv-mediad` | `nobody` (`65534`) | WebSocket fMP4 MSE video / PCMU audio relay (`0.0.0.0:8081` for HTTP fallback + proxied via `:443`; Host/Origin + HMAC token protected) |
| `22` | TCP | `dropbear` | `root` | SSH administration (`/bin/sh`; ships with OpenIPC blank password `-B` — immediately run `passwd`, add key to `/root/.ssh/authorized_keys`, and remove `-B` in `S50dropbear`) |
| `3702` / `5353` | UDP | `onvifd` | `root` | ONVIF WS-Discovery & mDNS (`cctv-xxxx.local`) |

---

## 4. Reproducible Build From Scratch (WSL2 / Ubuntu Linux)

### Prerequisites
- OpenIPC `fh8833v100` Buildroot toolchain (`arm-openipc-linux-musleabi-gcc` 13.3.0), `OpenIPC/openfullhan` checkout, and base OpenIPC `fh8833v100` rootfs (`nightly-20261203-c53672f`)
- Python venv with `ziglang` (`python -m ziglang cc`) for static ARMv6KZ soft-float musl builds (`fuss_adapter/build_fuss_fh8632.sh` & `sd_init/build_sd_initrd.sh`)
- Host tools: `mksquashfs`, `mkimage`, `depmod`, `mke2fs`, `qemu-arm-static`, `readelf`, `python3`, `gcc` (with ASan/UBSan; host GCC 15 supported via `0014`), `openssl`

### Step-by-Step Build Pipeline

```bash
# 1. Build OpenIPC Linux 3.0.8 kernel + cfg80211/mac80211 (with XM25QH64C, 30 MHz UART, AP Oops & GCC 13/15 patches)
git clone -b fullhan-fh8852v100 https://github.com/OpenIPC/linux.git linux_fh8852v100
git -C linux_fh8852v100 checkout 8a26d2e4
git -C linux_fh8852v100 apply "$PWD"/patches/linux/*.patch
cp patches/linux/fh8833v100.config linux_fh8852v100/.config
bash scripts/rebuild_kernel_fh8852v100.sh

# 2. Build SSV6006C USB Wi-Fi kernel module (ssv6x5x.ko)
git clone https://github.com/paolosabatino/ssv6x5x.git ssv6006c_paolo_build
git -C ssv6006c_paolo_build checkout a3e896f
git -C ssv6006c_paolo_build apply "$PWD"/patches/ssv6x5x/0001-fh8632v2-linux-3.0.8-usb-ssv6006c.patch
make -C "$PWD/linux_fh8852v100" M="$PWD/ssv6006c_paolo_build" ARCH=arm \
  CROSS_COMPILE=arm-openipc-linux-musleabi- KBUILD_TOP="$PWD/ssv6006c_paolo_build" \
  EXTRA_CFLAGS="-fno-ipa-sra -I$PWD/ssv6006c_paolo_build -I$PWD/ssv6006c_paolo_build/include" modules

# 3. Build clean-room FH8632V2 ISP v1 + MIPI + MIS2008 sensor libraries
make -C isp_fh8632v1 CROSS_COMPILE=arm-openipc-linux-musleabi-
make -C sensor_mis2008 CROSS_COMPILE=arm-openipc-linux-musleabi-

# 4. Build AP-capable wpa_supplicant 2.12 + static libnl-tiny
bash wpa_fh8632/build_wpa_fh8632.sh

# 5. Patch & cross-compile Fuss-Cam v0.10-fuss daemons (keeps upstream repo pristine)
bash fuss_adapter/build_fuss_fh8632.sh

# 6. Assemble deterministic, byte-identical XZ SquashFS rootfs + verify offline suites
bash scripts/build_openipc_image.sh
bash scripts/verify_all_offline.sh

# 7. Assemble & audit zero-UART SD auto-flash image (one_fh8632.bin)
python3 scripts/build_one_fh8632.py build \
  --mtd0 /path/to/mtd0_bootstrap.bin \
  --mtd2 /path/to/mtd2_uboot.bin \
  --kernel out/uImage.fh8833v100 \
  --rootfs out/rootfs.openipc-fuss-fh8632v2.squashfs \
  --output out/one_fh8632.bin
```

---

## 5. Recovery & Unbricking Runbook

1. **Software / Config Reset (No UART):** Hold the camera's physical reset button or delete `/mnt/persist/cctv/wpa.conf` over SSH/UART and reboot → camera re-enters `CCTV-Setup-XXXX` AP setup mode (`192.168.4.1`).
2. **SD-Card Full Recovery (No UART — works as long as `mtd0` + `mtd2` are intact):**
   - Put `release/v1.0/one_fh8632.bin` on a FAT32 microSD card (if the camera already flashed v1.0, bump `--timestamp` by `+1` with `build_one_fh8632.py` so `+0x08` differs from SPI NOR!).
   - Insert card and power cycle → wait ~2 minutes for automatic SPI NOR erase + write + reboot.
3. **U-Boot Serial Recovery (`115200 8N1`):**
   - Connect 3.3 V UART (`TX`, `RX`, `GND`), power on, and press **`E`** during the 1-second autoboot prompt.
   - Re-flash `mtd3` (`0x60000`, `0x200000`) and `mtd4` (`0x260000`, `0x400000`) from SD via `fatload mmc 0 0xA1000000 ...` + `sf erase` + `sf write`.
4. **Hardware SPI Clip Recovery (Last Resort — only if `mtd0` or `mtd2` is corrupted):**
   - Clamp an SOIC-8 clip onto the `XM25QH64C` chip with a 3.3 V CH341A / FT232H programmer (`flashrom -p ch341a_spi -w full_backup.bin`). Always keep your original 8 MiB factory dump (`mtd0..mtd7`) safe before experimenting with bootloaders.

---

## Unified CCTV System Framework (`UDCP v1`) & Factory Reset Handover
- `rootfs_overlay/etc/init.d/S99fusslink` runs `cctv-fusslink --device-class camera --platform fh8632v2 --events-file /run/fusslink/events.jsonl` (disabled until password set + `enabled=1`), exposing PTZ, White LED/Floodlight, IR Night, Snapshot, Reboot, and Factory Reset (`confirm: "RESET"`) uniformly to `https://fuss-cam.us` and `fuss-cam-mobile` via `C:\cctv-framework` (`UDCP v1`).
- `rootfs_overlay/usr/sbin/cctv-factory-reset` safely stops `S99fusslink`, scrubs `/mnt/persist/cctv` + `/run/fusslink`, runs `sync`, and supports `--delayed` reboot.
