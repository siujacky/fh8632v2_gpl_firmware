# Security Audit & Threat Model — Xiaoyi FH8632V2 (Stock vs OpenIPC + Fuss-Cam v1.0)

> **IMPORTANT — Read before deploying on a live network!**
> After flashing OpenIPC + Fuss-Cam v1.0:
> - There is **no default Web UI password** until you set one in **Settings → Password**.
> - OpenIPC's root SSH account ships with a **blank password** (`/etc/shadow` `root::...` and Dropbear `-B` in `/etc/init.d/S50dropbear`) on TCP port `22`.
> - `majestic` listens on all interfaces for **unauthenticated RTSP (`:554`) and HTTP snapshot/MJPEG (`:8080`)**.
>
> Always set a Web UI password, lock down or disable Dropbear SSH (`passwd` + key-only auth removing `-B`), and place cameras on an isolated VLAN (`CCTV-CamNet`) with **no internet access**.

---

## 1. Why Replace the Stock Xiaoyi Firmware (`5.5.00.00_202303141216`)

A static extraction and disassembly audit of the stock 8 MiB Xiaoyi FH8632V2 firmware identified severe privacy, telemetry, and remote-code-execution risks:

| Finding | Stock Xiaoyi Firmware | OpenIPC + Fuss-Cam v1.0 |
|---|---|---|
| **Cloud Control Plane & Telemetry** | 7 active outbound callback channels (`plt-api.xiaoyi.com`, `log.xiaoyi.com/info.gif`, `hch.xiaoyi.com:8443/9443`, `yicamera-router.mi-ae.com.sg`, Alibaba OSS / Tencent COS / Azure Blob) + hardcoded China DNS (`114.114.114.114`, `218.2.2.2`, `218.4.4.4`). | **Eliminated.** Zero Xiaoyi binaries exist anywhere in flash (`scripts/build_openipc_image.sh` enforces a strict zero-Xiaoyi build gate). Outbound internet routing and DNS are disabled by default (`internet=0`, `S99fusslink` stays idle until `enabled=1`). |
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
- **Read-only root filesystem:** `mtd4` is an immutable XZ SquashFS (`ro`); runtime writes go strictly to `mtd5` JFFS2 `/overlay`. Zero setuid/setgid binaries (`scripts/build_openipc_image.sh` fails the build if any exist).
- **Hardened HTTP/ONVIF server (`onvifd`):** Digest replay & nonce-count regression checks, Host/Origin CSRF checks, air-gapped remote link (`S99fusslink` stays asleep in its shell wait loop and never spawns `cctv-fusslink` unless `/mnt/persist/cctv/fusslink.conf` explicitly sets `enabled=1`), and `60 s` hardware watchdog (`fh_wdt`) self-healing recovery.

### Residual Attack Surfaces & Threat Model

| Surface | Risk Level | Details & Mitigation |
|---|---|---|
| **Stock U-Boot `auto_update_fw` (`one_fh8632.bin`)** | **Physical (microSD slot)** | Because stock `U-Boot 2010.06` remains in `mtd2`, inserting a FAT32 microSD card containing `one_fh8632.bin` with a differing `+0x08` UTC timestamp and power-cycling overwrites `0x000000–0x7DFFFF` without signature verification. Treat physical access to the camera / SD slot as root access. |
| **UART Console (`ttyS0`) & U-Boot `'E'` Prompt** | **Physical (PCB pads)** | Requires opening the enclosure and soldering 3.3 V TTL UART leads. |
| **Blank Root Password & Dropbear SSH (`:22`)** | **High (LAN)** | The OpenIPC base rootfs ships with an empty `root` password (`/etc/shadow` `root::...`) and Dropbear `-B` (allow blank password) in `/etc/init.d/S50dropbear`. **Immediately** run `passwd`, install SSH keys in **`/root/.ssh/authorized_keys`** (`chmod 700 /root/.ssh && chmod 600 /root/.ssh/authorized_keys`), and edit `/etc/init.d/S50dropbear` to **remove `-B` and add `-s`** (disable password logins), or disable `S50dropbear` completely. |
| **Unauthenticated LAN `majestic` HTTP (`:8080`) & RTSP (`:554`)** | **Medium (LAN)** | `majestic` listens on `0.0.0.0:554` (RTSP) and `0.0.0.0:8080` (`unsafe: true`, serving `/image.jpg` & `/mjpeg` without authentication so `onvifd` can fetch local snapshots on `127.0.0.1:8080/image.jpg`; `majestic` has no `webHost` loopback bind option and Linux `3.0.8` omits `CONFIG_NETFILTER`). **Mitigation:** Place cameras on an isolated VLAN (`CCTV-CamNet`) reachable only by your NVR / trusted LAN. If you do not need `/api/snapshot.jpg`, set `webPort: 0` in `/etc/majestic.yaml` and restart `S95majestic` to close `:8080`. |
| **Initial Web UI (`:80`/`:443`) & `cctv-mediad` (`:8081`)** | **Medium (LAN)** | Set a Web UI password immediately in **Settings → Password**. `cctv-mediad` (`:8081`) listens on `0.0.0.0` for HTTP WebSocket fallback and enforces Host/Origin validation plus HMAC stream tokens issued by `onvifd` once a Web UI password is set. |
| **Open Setup Hotspot (`CCTV-Setup-XXXX`)** | **Proximity (First Boot Only)** | Active *only* when `/mnt/persist/cctv/wpa.conf` is absent. Disables automatically as soon as Wi-Fi is configured. |

---

## 3. Production Hardening Checklist

1. **Isolate the camera VLAN:** Block all WAN/internet egress and DNS for camera subnets at your router/firewall (`DROP` forward to WAN) and restrict `:554` / `:8080` / `:22` to your NVR / admin host.
2. **Set a Web UI password:** Open `https://<camera-ip>/` → **Settings → Password** (also protects ONVIF/REST API endpoints with HTTP Digest and signs `cctv-mediad` WebSocket tokens).
3. **Trust the per-camera Root CA:** Download `https://<camera-ip>/ca.crt` so browsers and apps verify TLS without warnings.
4. **Harden or disable Dropbear SSH:**
   ```sh
   passwd                                    # set a strong unique root password
   mkdir -p /root/.ssh && chmod 700 /root/.ssh
   cat > /root/.ssh/authorized_keys <<'EOF'  # paste your Ed25519 public key
   ssh-ed25519 AAAA... admin@host
   EOF
   chmod 600 /root/.ssh/authorized_keys
   # Edit /etc/init.d/S50dropbear: remove '-B' and add '-s' (key-only auth), then restart:
   /etc/init.d/S50dropbear restart
   # Or disable SSH altogether if not needed:
   # /etc/init.d/S50dropbear stop && chmod -x /etc/init.d/S50dropbear
   ```
5. **(Optional) Close `majestic` `:8080`:** If you do not require `/api/snapshot.jpg`, set `webPort: 0` under `web:` in `/etc/majestic.yaml` and run `/etc/init.d/S95majestic restart`.
6. **Remove `one_fh8632.bin` from the microSD card** after initial flashing (even though `version same!!!` prevents a re-flash loop, removing the file keeps the card clean).
