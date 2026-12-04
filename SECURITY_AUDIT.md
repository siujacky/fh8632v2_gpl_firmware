# Security Audit & Threat Model — Xiaoyi FH8632V2 (Stock vs OpenIPC + Fuss-Cam v1.0)

> **IMPORTANT — Read before deploying on a live network!**
> After flashing OpenIPC + Fuss-Cam v1.0, there is **no default Web UI password**, RTSP port `554` (`majestic`) is unauthenticated on the LAN, and Dropbear SSH listens on port `22`. Always set a Web UI password in **Settings → Password**, change or lock root SSH (`passwd` / key-only auth), and place cameras on an isolated VLAN (`CCTV-CamNet`) with **no internet access**.

---

## 1. Why Replace the Stock Xiaoyi Firmware (`5.5.00.00_202303141216`)

A static extraction and disassembly audit of the stock 8 MiB Xiaoyi FH8632V2 firmware identified severe privacy, telemetry, and remote-code-execution risks:

| Finding | Stock Xiaoyi Firmware | OpenIPC + Fuss-Cam v1.0 |
|---|---|---|
| **Cloud Control Plane & Telemetry** | 7 active outbound callback channels (`plt-api.xiaoyi.com`, `log.xiaoyi.com/info.gif`, `hch.xiaoyi.com:8443/9443`, `yicamera-router.mi-ae.com.sg`, Alibaba OSS / Tencent COS / Azure Blob) + hardcoded China DNS (`114.114.114.114`, `218.2.2.2`, `218.4.4.4`). | **Eliminated.** Zero Xiaoyi binaries exist anywhere in flash (`build_openipc_image.sh` enforces a strict zero-Xiaoyi build gate). Outbound internet routing and DNS are disabled by default (`internet=0`, `cctv-fusslink` air-gapped until `enabled=1`). |
| **Covert Residential Bandwidth Relay ("SuperDevice")** | `p2p_tnp` silently calls `PPPP_Share_Bandwidth(1)` whenever paid cloud storage is off, registering with 6 obfuscated Mainland China P2P master IPs (`120.131.0.131`, `120.92.232.212`, `120.25.93.27`, `123.57.245.215`, `112.74.13.197`, `120.27.139.17`) and relaying arbitrary UDP traffic after a 2-byte trigger using hardcoded key `superkey_abcdefg9876543210`. | **Eliminated.** `p2p_tnp` completely removed. |
| **Unsigned Forced Remote OTA (`forceUpdate`)** | `cloud` supports silent `forceUpdate`; `extpkg.sh` has `rsa_pub_dec` **commented out** (MD5-only check over plain HTTP mirrors before `dd` to `/dev/mtdblock4`). | **Eliminated.** No cloud OTA client, no `cloud`/`extpkg.sh`/`upgrade_firmware`. |
| **Wi-Fi Password Exfiltration** | `libcommon.c` bundles plaintext `/tmp/wpa_supplicant.conf` into uploaded diagnostic tarballs; production `p2p_tnp` exposes `IOTYPE_FACTORY_IPCAM_WIFIINFO_REQ`. | **Eliminated.** `wpa.conf` lives strictly at `/mnt/persist/cctv/wpa.conf` (`chmod 600`), never uploaded; `onvifd` stores PBKDF2 PSKs rather than plaintext passphrases. |
| **Unauthenticated Local Services** | Always-on `inetd` running anonymous `ftpd /home` (`TCP/21`) and `telnetd` (`TCP/23`); AP-mode firmware upload socket on `TCP/6000`; hardcoded weak setup AP password `12345678`. | **Eliminated.** No `inetd`, no `ftpd`, no `telnetd`, no `TCP/6000` uploader. Open setup AP (`CCTV-Setup-XXXX`) runs *only* when unconfigured (no `wpa.conf`). |
| **SD-Card Linux Auto-Execution** | Stock `/home/app/lower_half_init.sh` and `/backup/init.sh` auto-executed `/tmp/sd/debug.sh`, `/tmp/sd/telnetd -l sh`, and `/tmp/sd/home_fh8632m` on boot. | **Eliminated.** Linux rootfs does not auto-execute scripts or binaries from microSD. |

---

## 2. Security Posture of OpenIPC + Fuss-Cam v1.0

### Protections Built In
- **Least-privilege network proxies:** `cctv-tlsd` (`:443`), `cctv-mediad` (`:8081`), and `cctv-fusslink` drop privileges to `nobody` (`uid/gid 65534`).
- **Local HTTPS/WSS (`:443`):** `cctv-tlsd` auto-generates a unique per-device ECDSA P-256 Root CA + SAN leaf certificate on first boot into `/mnt/persist/cctv/tls/` (`chmod 700`). No shared/baked private keys exist in any release image.
- **Read-only root filesystem:** `mtd4` is an immutable XZ SquashFS (`ro`); runtime writes go strictly to `mtd5` JFFS2 `/overlay`. Zero setuid/setgid binaries (`build_openipc_image.sh` fails the build if any exist).
- **Hardened HTTP/ONVIF server (`onvifd`):** Digest replay & nonce-count regression checks, Host/Origin CSRF checks, air-gapped remote link (`cctv-fusslink` exits cleanly unless explicitly paired/enabled), and `60 s` hardware watchdog (`fh_wdt`) self-healing recovery.

### Residual Attack Surfaces & Physical Threat Model

| Surface | Risk Level | Details & Mitigation |
|---|---|---|
| **Stock U-Boot `auto_update_fw` (`one_fh8632.bin`)** | **Physical (microSD slot)** | Because stock `U-Boot 2010.06` remains in `mtd2`, inserting a FAT32 microSD card containing `one_fh8632.bin` with a differing `+0x08` UTC timestamp and power-cycling overwrites `0x000000–0x7DFFFF` without signature verification. Treat physical access to the camera / SD slot as root access. |
| **UART Console (`ttyS0`) & U-Boot `'E'` Prompt** | **Physical (PCB pads)** | Requires opening the enclosure and soldering 3.3 V TTL UART leads. |
| **Default OpenIPC Root Password / Dropbear SSH (`:22`)** | **LAN** | Change the root password immediately (`passwd`) and/or install SSH public keys in `/etc/dropbear/authorized_keys` and disable password auth (`-s` in `/etc/init.d/S50dropbear`). |
| **Unauthenticated LAN RTSP (`:554`) & Initial Web UI (`:80`/`:443`)** | **LAN** | Set a Web UI password immediately in **Settings → Password** and keep cameras on an isolated VLAN (`CCTV-CamNet`) reachable only by your NVR / trusted LAN. |
| **Open Setup Hotspot (`CCTV-Setup-XXXX`)** | **Proximity (First Boot Only)** | Active *only* when `/mnt/persist/cctv/wpa.conf` is absent. Disables automatically as soon as Wi-Fi is configured. |

---

## 3. Production Hardening Checklist

1. **Isolate the camera VLAN:** Block all WAN/internet egress and DNS for camera subnets at your router/firewall (`DROP` forward to WAN).
2. **Set a Web UI password:** Open `https://<camera-ip>/` → **Settings → Password** (also protects ONVIF/REST API endpoints with HTTP Digest).
3. **Trust the per-camera Root CA:** Download `https://<camera-ip>/ca.crt` so browsers and apps verify TLS without warnings.
4. **Harden SSH:** SSH in as `root`, run `passwd` to set a strong unique password (or install an Ed25519 key in `/etc/dropbear/authorized_keys` and add `-s` to Dropbear options), or stop `S50dropbear` if SSH is not needed.
5. **Remove `one_fh8632.bin` from the microSD card** after initial flashing (even though `version same!!!` prevents a re-flash loop, removing the file keeps the card clean).
