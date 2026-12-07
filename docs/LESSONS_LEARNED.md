# Lessons Learned — Xiaoyi Fullhan FH8632V2 OpenIPC + Fuss-Cam Bring-Up

This retrospective documents the **12 real-silicon hardware and software pitfalls** encountered while replacing 100% of the Xiaoyi cloud firmware on the Fullhan `FH8632V2` (`MIS2008` + `SSV6006C` + `XM25QH64C` + PTZ) with OpenIPC Linux `3.0.8` + clean-room FH8632V2 ISP v1 + Fuss-Cam `v0.10-fuss`. Each entry captures the exact symptom, root cause, verified fix, and how to avoid regressing it.

---

## Lesson 1: FH8833 / FH8632V2 UART Clock Divisor (`30 MHz` vs `16.67 MHz`)

- **Symptom:** Booting a kernel compiled from OpenIPC's `fullhan-fh8852v100` Linux `3.0.8` tree produced garbled serial output immediately after `Uncompressing Linux... done, booting the kernel.`
- **Root Cause:** `drivers/tty/serial/fh_serial.h` hardcodes `UART_CLOCK_FREQ (16666667)` for FH8852/FH8856 (`15–16.67 MHz` APB UART clock), whereas `FH8833` / `FH8632V2` feeds UART0 with a **`30 MHz`** clock (`BAUDRATE_115200` divisor is off by ~1.8×).
- **Fix:** Guarded `UART_CLOCK_FREQ` with `#ifdef CONFIG_ARCH_FH8833` → `(30000000)` in `patches/linux/0001-fh8833-uart-30mhz-and-xm25qh64c-spi-nor.patch`.
- **Takeaway:** Always verify `UART_CLOCK_FREQ` when porting between Fullhan FH885x and FH8833/FH8632 silicon families.

---

## Lesson 2: 64 MiB DDR Non-Overlapping Memory Map (`mem=36M` + VMM + VBus + ARC)

- **Symptom:** Loading media modules (`vmm.ko`, `rtvbus.ko`) caused silent hangs or kernel memory corruption when using default FH8856 memory sizes, or `bgm.ko` crashed on probe.
- **Root Cause:** The FH8632V2 has **`64 MiB` (`512 Mbit`) DDR** starting at `0xA0000000` (`0xA0000000–0xA3FFFFFF`), shared strictly between:
  1. Linux kernel RAM (`mem=36M`): `0xA0000000 – 0xA23FFFFF` (`36,864 KiB`)
  2. VMM / MMZ pool (`27,584 KiB`): `0xA2400000 – 0xA3EEFFFF`
  3. ARM↔ARC VBus ring (`64 KiB`): `0xA3EF0000 – 0xA3EFFFFF`
  4. ARC RT-Thread DSP (`1,024 KiB`): `0xA3F00000 – 0xA3FFFFFF`
  - Additionally, FH8632V2 silicon has no hardware BGM block, so loading `bgm.ko` fails/stalls.
- **Fix:** Implemented dynamic DDR calculation in [`rootfs_overlay/usr/bin/load_fullhan`](../rootfs_overlay/usr/bin/load_fullhan) (verified across 4 DDR configs in `verify_all_offline.sh`) and skipped `bgm.ko` on FH8632V2.

---

## Lesson 3: `rtvbus.ko` PMU IRQ Offsets & `GPIO13` Sensor Reset Sequencing

- **Symptom:** Stock OpenIPC `fh8833v100` `rtvbus.ko` failed to wake the ARC coprocessor (`ARC is running.` never appeared or IPC timed out), and `MIS2008` failed I2C probe if released before ARC booted.
- **Root Cause:**
  1. OpenIPC's `fh8833v100` rootfs accidentally shipped `FH8856`'s `rtvbus.ko`, where the ARM↔ARC PMU doorbell IRQ register offsets (`0x1e4`/`0x1f0`/`0x1f4`) are swapped relative to `FH8833`/`FH8632V2` (`0x1f0`/`0x1e4`/`0x1e8`).
  2. `MIS2008` (`i2c-0 0x30`) requires `GPIO13=0` before ARC starts `rtthread_arc_FH8632.bin`, then `GPIO13=1` once ARC is up and before `media_process`/`isp`/`vpu` load.
- **Fix:** Deterministic 3-instruction patch in [`scripts/build_openipc_image.sh`](../scripts/build_openipc_image.sh) with strict pre/post opcode assertions, plus exact 9-step boot ordering in `load_fullhan`.

---

## Lesson 4: FH8632V2 ISP v1 vs OpenIPC ISP v2 ABI & MMIO Mismatch

- **Symptom:** OpenIPC's default `fh8833v100` `isp.ko` and `libisp.so` crashed/hung immediately when `majestic` started streaming.
- **Root Cause:** OpenIPC's `fh8833v100` image ships **ISP v2** (`isp.ko` mapped at `0xEA000000` + ISP v2 userspace ABI), whereas `FH8632V2` (`plat_id=0x46488302`) contains **ISP v1** hardware (`ISPP @ 0xE8400000` IRQ 7, `ISPF @ 0xE8500000` IRQ 8).
- **Fix:** Paired `isp_fh8632v1.ko` (ISP v1 kernel driver) with a **100% clean-room userspace ISP v1 engine** ([`isp_fh8632v1/libisp_fh8632v1.c`](../isp_fh8632v1/libisp_fh8632v1.c) + [`libmipi_fh8632v1.c`](../isp_fh8632v1/libmipi_fh8632v1.c)) and clean-room `MIS2008` sensor library ([`sensor_mis2008/mis2008_mipi.c`](../sensor_mis2008/mis2008_mipi.c)) implementing the exact `104`-byte `isp_sensor_if` ABI expected by `majestic`.

---

## Lesson 5: The "All-Red / Magenta Snapshot" Bug (`GRBG` Bayer Channel Permutation & `ISPF+0x610`)

- **Symptom:** First live `1920×1080` snapshots streamed reliably at 20 fps, but the entire frame was heavily tinted red/magenta with washed-out contrast.
- **Root Cause (4 compounding ISP v1 register details):**
  1. **Hardware BLC unconfigured:** `ISPP+0x094` & `ISPP+0x098` needed `0x00100010` black-level clamp.
  2. **WB gain register slot swap (`Tab_FmtCc2Ch`):** For `MIS2008`'s **`GRBG`** Bayer order (`bayer=1` in Fullhan ISP v1), `ISPF+0x638` packs **`[R << 16 | Gr]`** and `ISPF+0x63C` packs **`[Gb << 16 | B]`** (swapped vs RGGB!). Writing RGGB gain slots amplified Red and starved Green/Blue.
  3. **`ISPF+0x610` bit 8:** Leaving bit 8 set bypassed/corrupted the WB+CCM+Gamma pipeline; clearing bit 8 (`ISPF+0x610 = 0x06FFA028`) cleanly enables WB + CCM + RGB Gamma + YNR 2D denoise.
  4. **Linear output without sRGB Gamma:** Programming a clean-room 160-node IEC 61966-2-1 sRGB 2.2 Gamma LUT into `ISPF+0x9000..0x95FF` + `AWB0`-metered Auto-Exposure (`U28.4` integration time up to `1110` lines + `U10.6` sensor gain `0x40..0x800`) produced crisp, neutral true-color `1920×1080` frames (neutral grey patch measured `RGB [123.0, 121.2, 120.7]`).
- **Fix:** Implemented all 4 stages in [`isp_fh8632v1/libisp_fh8632v1.c`](../isp_fh8632v1/libisp_fh8632v1.c).

---

## Lesson 6: `XM25QH64C` (`0x204017`) Unrecognized JEDEC ID in Linux `3.0.8` `m25p80.c`

- **Symptom:** U-Boot probed the 8 MiB SPI NOR chip fine (`SF: Got idcode 20 40 17 20 40 -> default_flash_8M`), but Linux `3.0.8` logged `m25p80 spi0.0: unrecognized JEDEC id 204017` and created **zero `/dev/mtd*` devices**, making SPI NOR flashing from Linux impossible.
- **Root Cause:** `drivers/mtd/devices/m25p80.c` listed `XM25QH64A` (`0x207017`) but not the newer **`XM25QH64C` (`0x204017`)** XMC 64 Mbit SPI NOR variant.
- **Fix:** Added `{ "XM25QH64C", INFO(0x204017, 0, 64 * 1024, 128, 0, 0) },` to `m25p80.c` (`patches/linux/0001-fh8833-uart-30mhz-and-xm25qh64c-spi-nor.patch`), immediately exposing all 8 partitions (`mtd0..mtd7`) in Linux.

---

## Lesson 7: Linux `3.0.8` `/proc/meminfo` Missing `MemAvailable`

- **Symptom:** The Fuss-Cam Web UI reported **`0 MB` available RAM** even though `free -m` showed ~`24 MiB` free.
- **Root Cause:** Linux did not add the `MemAvailable:` field to `/proc/meminfo` until kernel `3.14`. `onvifd` parsed only `MemAvailable:`.
- **Fix:** Patched `onvifd` via [`fuss_adapter/apply_fh8632_patch.py`](../fuss_adapter/apply_fh8632_patch.py) to fall back to `MemFree + Buffers + Cached` whenever `MemAvailable:` is absent.

---

## Lesson 8: Web UI & Backend Hardware Alignment (Swann → FH8632V2)

- **Symptom:** Porting Fuss-Cam directly from `SWIFI-SE3KPT` left mismatched UI affordances (`4:3` `2304×1728` / `960×720` aspect ratio, broken `/stream=1` URL regex, `Video app: NOT running`, Swann-only `VF` / `Raw Open-ISP` / `A/B OTA` tabs, and blank stepper telemetry).
- **Fix:** Updated [`fuss_adapter/apply_fh8632_patch.py`](../fuss_adapter/apply_fh8632_patch.py) (surgical staging patcher keeping the upstream Fuss-Cam checkout 100% unmodified) to set `16:9` (`1920×1080` HD / `640×360` SD), exact `/stream=0` & `/stream=1` RTSP URLs, live `majestic` detection, live FH8632 stepper telemetry in `/api/debug`, `"platform": "fh8632v2-openipc"`, and hide Swann-only controls. Verified with `212/212` `onvifd` unit tests.

---

## Lesson 9: Hardware Watchdog Device Naming (`/dev/watchdog` vs `/dev/watchdog0`) & Unexpected Close

- **Symptom:** Even though `CONFIG_FH_WATCHDOG=y` (Synopsys DesignWare `fh_wdt.0`) was compiled into the kernel and active at `/dev/watchdog`, the Web UI showed **`Watchdog: not available (No such file or directory)`**.
- **Root Cause:** `onvifd` opens `/dev/watchdog0`, whereas Fullhan's `fh_wdt.c` registers `/dev/watchdog` (`misc 10, 130`), and our initial `S34fh8632_hw` symlink had target and link swapped (`ln -s /dev/watchdog0 /dev/watchdog` instead of `ln -s /dev/watchdog /dev/watchdog0`).
- **Important Hardware Behavior (`fh_wdt.c`):** Once opened, DesignWare WDT cannot be disabled in hardware, and `fh_wdt_release()` calls `del_timer(&fh_wdt.timer)` immediately on unexpected close without magic `'V'`, causing a hard SoC reset in ~2–4 s. Without a clean `SIGTERM` magic-close handler, running `reboot` causes `fh_wdt` to hard-reset the SoC mid-shutdown before `rcK` and JFFS2 flush can finish. Additionally, because this board revision hardwires `SSV6006C` to 3.3 V with no power-cycle GPIO (`port_wifi_pwr=255` in stock `cpld_periph.ko`), a software-only warm `reboot` after `ssv6x5x-sw.bin` has been loaded into `SSV6006C` SRAM can leave `usb 1-1` unresponsive on EP0 until a cold power-cycle (even after `jump_to_rom()`; full `HAL_DETACH_USB_HCI` + `SET_RG_REBOOT(1)` teardown is tracked as a future enhancement).
- **Fix:** (1) Symlink `/dev/watchdog0 -> /dev/watchdog` in [`rootfs_overlay/etc/init.d/S34fh8632_hw`](../rootfs_overlay/etc/init.d/S34fh8632_hw) (or the reverse fallback if only `/dev/watchdog0` exists); (2) clean `SIGTERM`/`SIGINT` (`sigaction` without `SA_RESTART`) + pre-reboot magic-close (`'V'`) disarm in `onvifd` under `FH8632_BOARD` (crashes, hangs, `SIGKILL`, and 10-minute RTSP starvation never write `'V'` and still hard-reset the SoC); and (3) `register_reboot_notifier()` in `ssv6x5x` (`hwif/usb/usb.c`) calling `jump_to_rom()` safely on reboot while clearing `jump_to_rom`/`usb_param` before `sc` teardown on unload. Verified live (`[wdt] set topval: 5`, `armed, 60 s timeout, fed every 5 s`, stable past 37 min uptime, zero `unexpected close` on clean `reboot`).

---

## Lesson 10: Stock U-Boot `auto_update_fw` (`one_fh8632.bin`) & `mtd1` CRC32 Format

- **Discovery:** Disassembling stock `mtd2_uboot.bin` (`0xA080E4E8–0xA080E65C`) revealed that stock U-Boot automatically checks FAT32 partition 1 for `one_fh8632.bin` on every boot, compares **only** the 32-bit LE UTC timestamp at `mtd0+0x08` against SPI NOR `0x000008`, and if different erases and writes `0x000000..0x7DFFFF` (`0x7E0000` bytes — preserving `mtd6` `mfc` and `mtd7` `conf` intact!).
- **Pitfall Avoided:** Disassembling `0xA080C0EC–0xA080C210` revealed stock U-Boot checks a `64 KiB` env block (`CRC32` over `0xFFFC` bytes) at `0x010000` (`mtd1`), with a 2 KiB backup fallback at `0x00E000` only on CRC failure. Generating `mtd1` deterministically with `zlib.crc32(env[4:65536])` eliminated all `bad CRC` warnings on first cold boot.
- **Verification:** Confirmed live on real silicon: flashing `one_fh8632.bin` updated `mtd0..mtd5`, printed `version same!!!` on the very next boot with the SD card still inserted (zero flash loop), booted straight into OpenIPC Linux `3.0.8`, and left `/dev/mtd6` and `/dev/mtd7` SHA-256 hashes 100% identical bit-for-bit.

---

## Lesson 11: Linux `3.0.8` + `wpa_supplicant 2.12` AP Mode & `SSV6006C` VIF Quirks

This was caught **only** by live-testing fresh-boot AP setup mode (`CCTV-Setup-XXXX` @ `192.168.4.1`) on real silicon:

1. **OpenIPC `wpa_supplicant` v2.10 lacks `CONFIG_AP=y`:** Printed `AP mode support not included in the build`. Solved by cross-compiling `wpa_supplicant 2.12` + `libnl-tiny` with `CONFIG_AP=y` for ARMv6KZ musl ([`wpa_fh8632/build_wpa_fh8632.sh`](../wpa_fh8632/build_wpa_fh8632.sh)).
2. **Pre-3.8 `<linux/neighbour.h>` missing `NTF_SELF`:** Passed `-DNTF_SELF=0x02` in `EXTRA_CFLAGS`.
3. **Pre-3.4 `nl80211` rejects `NL80211_CMD_UNEXPECTED_FRAME` (`-95`):** `nl80211_mgmt_subscribe_ap()` called `nl80211_register_spurious_class3()` and jumped to `out_err`. Patched to tolerate `-EOPNOTSUPP`.
4. **Pre-3.2 `nl80211` rejects `NL80211_CMD_REGISTER_BEACONS` (`-95`):** `nl80211_get_wiphy_data_ap()` returned `NULL` on `-EOPNOTSUPP`, aborting `Set beacon`. Patched to release `w->nl_beacons` cleanly and continue starting AP beacons without optional OLBC snooping.
5. **Pre-AP 10-second scan stall:** Without `ap_scan=2` in `/tmp/wpa-ap.conf`, `wpa_supplicant` spent 10 s doing a wildcard station scan before entering AP mode. Adding `ap_scan=2` in `S99network`'s `ap_start()` makes `CCTV-Setup-XXXX` beacon in <1 s.
6. **`CONFIG_NO_CONFIG_WRITE=y` rejects `update_config=1`:** Filtered out `^update_config=` in `S99network` when writing `/run/net/wpa.conf`.
7. **`SSV6006C` (`ssv6x5x.ko`) AP ↔ Station VIF Reset (and NEVER `rmmod`!):** Switching `wlan0` between Station and AP modes requires `ifconfig wlan0 down; sleep 1; ifconfig wlan0 0.0.0.0 up; sleep 1` so `ssv6x5x` reloads chip firmware (`Jump to ROM`). **Never run `rmmod ssv6x5x` on `fh_otg`:** USB URB teardown in `ssv6xxx_usb_exit` hangs in uninterruptible D-state (`fail rx status received:-2`).
8. **Linux `3.0.8` `mac80211`/`cfg80211` AP Client-Join Kernel NULL-Pointer Oops (`patches/linux/0002-fix-ap-new-station-uninitialized-sinfo-oops.patch`):** When a phone or laptop first associated to `CCTV-Setup-XXXX`, `nl80211_new_station -> ieee80211_add_station -> sta_info_finish_insert -> cfg80211_new_sta -> nl80211_send_station` immediately crashed with a kernel Oops inside `__nla_put()` / `memcpy()` at stack-garbage address `0x0000021c`, killing `wpa_supplicant`. Root cause: `sta_info_finish_insert()` (`net/mac80211/sta_info.c`) declared `struct station_info sinfo` uninitialized on the stack (setting only `sinfo.filled = 0` and `sinfo.generation`), while a Fullhan vendor backport in `nl80211_send_station()` (`net/wireless/nl80211.c:2212`) checked `if (sinfo->assoc_req_ies)` without checking `sinfo->filled & STATION_INFO_ASSOC_REQ_IES`. Fixed in both places (`memset(&sinfo, 0, sizeof(sinfo))` in `mac80211` + `STATION_INFO_ASSOC_REQ_IES` guard in `cfg80211`).
9. **`ssv6x5x` AP → Station `direct probe timed out` (`smac/dev.c`):** When `wpa_supplicant` left AP mode after saving Wi-Fi credentials on `http://192.168.4.1/setup`, `ssv6200_change_interface(AP -> STATION)` cleared `sc->ap_vif` and set `vif->type = NL80211_IFTYPE_STATION` *without* clearing `sc->bq4_dtim`, calling `SSV_UNHALT_MNGQ_UNTIL_DTIM()`, or calling `ssv6xxx_beacon_release()`. When `ifconfig wlan0 down` then called `ssv6200_remove_interface()`, `if (vif->type == NL80211_IFTYPE_AP)` evaluated false, leaving `sc->bq4_dtim = true` and `sc->beacon_usage = 1` stuck in driver RAM so station management frames (direct probes) bypassed Q4 and timed out! Fixed in both `ssv6200_change_interface()` and `ssv6200_remove_interface()` (`patches/ssv6x5x/0001-fh8632v2-linux-3.0.8-usb-ssv6006c.patch`).
10. **High-Detail 1080p Snapshot Buffer Limit (`FH8632_SNAP_MAX_BYTES`):** `onvifd` defaulted `SNAP_MAX` to `256 KiB`, which worked on dim/low-detail scenes (`~66 KiB`) and is asserted by the upstream VFR1 ring unit test, but returned HTTP `503` on bright, high-detail `1920×1080` `majestic` JPEGs (`~338–366 KiB`). Raised `FH8632_SNAP_MAX_BYTES` to `1 MiB` (`1024 KiB`) in `fh8632_hw.h` and wired `onvifd`'s `FH8632_BOARD` `majestic` snapshot path to allocate `FH8632_SNAP_MAX_BYTES` (leaving VFR1 `SNAP_MAX = 256 KiB` untouched so all 212/212 upstream `onvifd` ASan unit tests pass). Verified live serving a `337,731`-byte JPEG with HTTP `200 OK`.

---

## Lesson 12: GCC 13/15 Cross-Compilation of Linux `3.0.8` & Pristine Upstream Trees

- **Symptom:** Building Linux `3.0.8` (released 2011) with Buildroot cross-GCC `13.3.0` on a modern host with **host GCC 15** fails immediately on missing `include/linux/compiler-gcc13.h`, host `scripts/unifdef.c` C23 `constexpr` keyword collision, and `scripts/mkcompile_h`.
- **Fix:** Preserved all 5 minimal build compatibility patches in `patches/linux/0010–0014*.patch`, and kept the upstream Fuss-Cam checkout completely unmodified by staging every Fuss-Cam modification through a surgical Python staging patcher (`fuss_adapter/apply_fh8632_patch.py`).

---

## Lesson 13 — Dual-Motor PTZ Architecture (`PWM1/2/4/5` Pan + `GPIO46/41/34/17` Tilt), Stepper Stall Speed & `CONFIG_HZ=100` Pacing

- **Symptom:** Neither Pan nor Tilt physically moved on real `FH8632V2` hardware (`hw_ver[8]=='1'`) despite `/api/ptz` returning `200 OK` and position counters updating.
- **Root Cause (4 compounding hardware discoveries from stock `dmesg.txt` + ARM disassembly of `pwmv2-fullhan.ko`, `gpio_wave.ko`, and `dispatch`):**
  1. **Two completely separate physical stepper interfaces — NOT a single `GPIO61`-muxed PWM driver:** On `hw_ver[8]=='1'` boards, **Pan** (`3680` half-steps, `/dev/stepper1`, stock `dir = 3/4`) is driven by `/dev/fh_pwm` (`PWM1[2]=PAD22, PWM2[1]=PAD23, PWM4[1]=PAD28, PWM5[1]=PAD29`, `mask = 0x36`), while **Tilt** (`1040` half-steps, `/dev/stepper0`, stock `dir = 1/2`) is driven independently by 4-GPIO 8-phase half-step waveforms on **`GPIO46 (PAD32), GPIO41 (PAD26), GPIO34 (PAD17), GPIO17 (PAD18)`** using `{0x9, 0x1, 0x3, 0x2, 0x6, 0x4, 0xc, 0x8}`. `GPIO61` is the speaker amplifier enable (`port_audio_enable=61`), not a PTZ mux.
  2. **PWM UAPI struct ABI + `ENABLE_MUL_PWM` ioctl + missing `GLOBAL_CTRL2` 0→1 edge:** Early `fh8632_hw.c` had an extra `shadow_enable` field (76 B vs kernel 72 B `struct fh_pwm_chip_data`), passed bitmask `0x36` to single-channel `SET_PWM_ENABLE` (`cmd 5`) instead of `ENABLE_MUL_PWM` (`cmd 6`), and did not clear `GLOBAL_CTRL2` before re-arming.
  3. **Stepper stall from 5× overspeed & wrong steps-per-cycle:** Stock `pwmv2-fullhan.ko` uses `YI_STEPS_PER_T = 8` half-steps per PWM pulse and `YI_BASE_PERIOD_NS = 10,000,000 ns` (`10 ms` cycle = `1250 us`/half-step, `37.5%` duty, `3680 / 8 = 460` pulses = `4.6 s`), and `dispatch` drives Tilt at `1100–1150 us`/half-step. `onvifd`'s `speed_period(1.0)` sends `500 us` (`2 ms` cycle = `500 Hz`), which exceeds the 5 V geared stepper's pull-in torque and stalls it in place.
  4. **Linux `3.0.8` `CONFIG_HZ=100` without `CONFIG_HIGH_RES_TIMERS` + `GPIO16`/`PAD22` collision:** Without `CONFIG_HIGH_RES_TIMERS`, `nanosleep(1150 us)` sleeps `10–20 ms` (1–2 jiffies), causing a `1040`-step Tilt calibration sweep to exceed `onvifd`'s `6.4 s` deadline. In addition, `GPIO16` shares `PAD22` with `PWM1[2]` — leaving `FH8632_GPIO_BUTTON = 16` caused `onvifd` to poll Pan's `PWM1` pad as an active-low factory-reset button (the real board uses `/proc/driver/sadc`).
- **Fix:** Rewrote `fuss_adapter/fh8632_hw.c` into two independent hardware backends: `/dev/fh_pwm` Pan (`YI_STEPS_PER_T=8`, `>= 1250 us`/half-step = `>= 10 ms` period, 37.5% duty, stock `RIGHT`/`LEFT` quarter-period phases, pre-stop `GLOBAL_CTRL2` reset) and a dedicated 4-GPIO 8-phase Tilt `pthread` worker (`GPIO46/41/34/17`, `>= 1180 us` UP / `>= 1150 us` DOWN per stock `hw_ver[57:60]="115"`, adaptive `CLOCK_MONOTONIC` + `sched_yield()` sub-jiffy pacing using `clocksource_fh`, and guaranteed `(0,0,0,0)` coil de-energization on stop/completion). Pre-exported Tilt GPIOs LOW in `S34fh8632_hw`, disabled `FH8632_GPIO_BUTTON` (`255`), copied stock `hw_ver` calibration defaults (`CAL_US = 1250 us`, `home_pos = [-0.10, -0.80]` matching `def_x=55%` / `def_y=10%` level horizon), added live 8-phase GPIO worker unit tests in `test_fh8632_hw.c`, and shipped in `v1.0.3` (UTC `0x6B132E86`).

## 10. Factory Reset, Portable Build Paths & Unified `UDCP v1` Cloud Controls
- Added `rootfs_overlay/usr/sbin/cctv-factory-reset` (stops `S99fusslink`, scrubs `/mnt/persist/cctv` + `/run/fusslink`, `sync`, supports `--delayed` reboot) and BusyBox `sh -n` lint checks in `scripts/build_openipc_image.sh`.
- Auto-detected `REPO_ROOT` and `FUSS_REPO` fallback (`/mnt/c/cctv-1-fuss-cam`) across `fuss_adapter/build_fuss_fh8632.sh`, `scripts/build_openipc_image.sh`, and `scripts/verify_all_offline.sh` so offline builds work identically in both `openipc_fuss/` and standalone clones.
- Wired `S99fusslink` to launch `cctv-fusslink --device-class camera --platform fh8632v2 --events-file /run/fusslink/events.jsonl` for unified `UDCP v1` control (PTZ, White LED/Floodlight, IR Night, Snapshot, Reboot, Factory Reset) and added the password-first `#fc_pw_banner` + HTTP `403` onboarding guide to `apply_fh8632_patch.py`.
