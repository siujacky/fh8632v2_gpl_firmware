# Security Policy & Coordinated Vulnerability Disclosure

This repository (`fh8632v2_gpl_firmware`) follows a **Coordinated Vulnerability Disclosure (CVD)** model aligned with the [CERT/CC Vulnerability Disclosure Policy](https://certcc.github.io/certcc_disclosure_policy/).

---

## Supported Versions

Only the latest release on `main` receives security fixes and rebuilds:

| Release | Supported | Notes |
|---|---|---|
| **`v1.0.3`** (latest) | Yes | Active maintenance — dual-motor PTZ + stock `hw_ver` calibration |
| `v1.0.2` / `v1.0.1` / `v1.0` | No | Upgrade to `v1.0.3` or later |
| Stock Xiaoyi / Yi firmware (`5.5.00.00_*`) | Out of scope (third-party) | See *Third-Party / Stock Firmware Vulnerabilities* below |

---

## Reporting a Vulnerability in `fh8632v2_gpl_firmware`

**Please do NOT open a public GitHub issue for an unpatched security vulnerability.**

1. **Preferred Channel — GitHub Private Vulnerability Reporting:**
   Use **Security -> Advisories -> Report a vulnerability** on [`https://github.com/siujacky/fh8632v2_gpl_firmware/security`](https://github.com/siujacky/fh8632v2_gpl_firmware/security).
2. **What to Include in Your Report:**
   - Affected component(s) and firmware release tag / commit SHA (e.g., `onvifd`, `cctv-tlsd`, `cctv-mediad`, `cctv-fusslink`, `fh8632_hw.c`, init scripts, or kernel patches).
   - Clear technical description of the root cause and security impact.
   - Minimal, reproducible proof-of-concept or verification steps (avoid uploading private flash dumps `mtd6`/`mtd7`, MAC addresses, or personal Wi-Fi credentials).
   - Suggested remediation or patch, if available.
   - Your preferred attribution/credit (or whether you prefer to remain anonymous).

---

## Disclosure Timeline (CERT/CC-Aligned)

- **Acknowledgment:** Within **5 business days** of receiving your report.
- **Triage & Assessment:** Within **14 days**, we will confirm scope, severity (CVSS v3.1 / CWE), and remediation plan.
- **Coordinated Public Disclosure:** Default **45-day** coordination window from initial report (aligned with the [CERT/CC Vulnerability Disclosure Policy](https://certcc.github.io/certcc_disclosure_policy/)), or earlier by mutual agreement once a fixed release is published. Extensions may be coordinated if an active fix requires additional hardware testing.

---

## Scope & Known Residual Surfaces

Before reporting, please review [`SECURITY_AUDIT.md`](SECURITY_AUDIT.md), which documents known design boundaries and required post-flash hardening steps:
- Setting a Web UI password (**Settings -> Password**) and hardening or disabling Dropbear SSH (`S50dropbear`).
- Isolating cameras on a dedicated IoT/CCTV VLAN with WAN egress blocked.
- Physical microSD/UART surfaces inherited from the factory `U-Boot 2010.06` bootloader (`mtd2`).

---

## Third-Party / Stock Xiaoyi & Yi Firmware Vulnerabilities

This project is an independent clean-room open-source firmware replacement and is **not affiliated with** Shanghai Xiaoyi Technology Co., Ltd., Yi Technology, Kami Vision, Inc., or Fullhan Microelectronics.

To report vulnerabilities in **stock proprietary Xiaoyi / Yi / Kami firmware**, please coordinate directly with the manufacturer and national vulnerability coordinators:
- **Kami Vision / Yi Technology Security Contact:** `privacy@kamiapp.com` (PGP key available on `keyserver.ubuntu.com`) / legacy `support@xiaoyi.com`
- **CERT/CC VINCE:** `https://kb.cert.org/vince/`
- **CISA Vulnerability Reporting:** `https://www.cisa.gov/report`

---

## Safe Harbor

We support good-faith security research conducted against firmware and software you own or have explicit authorization to test. We will not pursue legal action against researchers who follow this policy, avoid accessing or modifying third-party devices/data, and give reasonable opportunity for coordinated remediation prior to public disclosure.
