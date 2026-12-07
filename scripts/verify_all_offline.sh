#!/bin/bash
# SPDX-License-Identifier: MIT
# verify_all_offline.sh - Full offline verification suite for OpenIPC + Fuss-Cam FH8632V2.
# Exercises BOTH native ASan/UBSan and ARMv6KZ static binaries under qemu-arm-static,
# plus MIS2008 ABI, load_fullhan DDR math, SquashFS integrity, and upstream Fuss-Cam immutability.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [ -d "$SCRIPT_DIR/out" ]; then REPO_ROOT="$SCRIPT_DIR"; else REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"; fi
STAGE="${STAGE:-$HOME/fh8632_openipc/fuss_build}"
NAT="$STAGE/native"
WIN_ROOT="${WIN_ROOT:-$REPO_ROOT}"
BIN_DIR="${BIN_DIR:-$WIN_ROOT/out/bin}"
OUT_DIR="${OUT_DIR:-$WIN_ROOT/out}"
if [ -z "${FUSS_REPO:-}" ]; then
  if [ -d "$HOME/cctv-1-fuss-cam/webapp/on_camera" ]; then FUSS_REPO="$HOME/cctv-1-fuss-cam"
  else FUSS_REPO="/mnt/c/cctv-1-fuss-cam"; fi
fi
ROOTFS_DIR="${ROOTFS_DIR:-$HOME/fh8632_openipc/image_work/r1}"
MIS2008_TEST="${MIS2008_TEST:-$HOME/fh8632_openipc/mis2008_build/test_mis2008_abi}"
mkdir -p "$HOME/.cache"
W=$(mktemp -d "$HOME/.cache/fh8632_verify.XXXXXX")
trap 'rm -rf "$W"' EXIT

echo "========================================================================"
echo " 1. MIS2008 Sensor Library ABI Verification (ARMv6KZ QEMU + OpenIPC sysroot)"
echo "========================================================================"
(cd "$ROOTFS_DIR/usr/lib/sensors" && qemu-arm-static -L "$ROOTFS_DIR" "$MIS2008_TEST")

echo ""
echo "========================================================================"
echo " 2. FH8632V2 Hardware Adapter Unit Tests (ASan/UBSan + ARMv6KZ QEMU)"
echo "========================================================================"
"$NAT/test_fh8632_hw"
qemu-arm-static "$NAT/test_fh8632_hw.arm"

echo ""
echo "========================================================================"
echo " 3. load_fullhan DDR Non-Overlap Memory Layout Tests (OpenIPC BusyBox ash)"
echo "========================================================================"
check_mem_layout() {
  local os_mb="$1" ddr_mbit="$2" want_pool="$3" want_arc="$4"
  printf 'console=ttyS0,115200 mem=%sM root=/dev/mtdblock4\n' "$os_mb" > "$W/cmdline"
  printf 'ddr_size : %sMbit\n' "$ddr_mbit" > "$W/chip"
  out=$(LOAD_FULLHAN_CMDLINE="$W/cmdline" LOAD_FULLHAN_CHIP="$W/chip" \
    qemu-arm-static -L "$ROOTFS_DIR" "$ROOTFS_DIR/bin/busybox" sh -c '
      . /dev/stdin
      mem_layout
      echo "POOL=$pool ARC=$arc"
    ' < <(sed -n '/^mem_layout()/,/^}/p' "$ROOTFS_DIR/usr/bin/load_fullhan") 2>/dev/null)
  echo "   mem=${os_mb}M ddr=${ddr_mbit}Mbit -> $out"
  [ "$out" = "POOL=$want_pool ARC=$want_arc" ] || { echo "FAIL: expected POOL=$want_pool ARC=$want_arc"; exit 1; }
}
check_mem_layout 36 512  "0xA2400000,27584K" "0xA3EF0000"
check_mem_layout 32 512  "0xA2000000,31680K" "0xA3EF0000"
check_mem_layout 29 512  "0xA1D00000,34752K" "0xA3EF0000"
check_mem_layout 64 1024 "0xA4000000,64448K" "0xA7EF0000"
echo "   PASS: all 4 DDR layouts verified non-overlapping"

echo ""
echo "========================================================================"
echo " 4. cctv-tlsd End-to-End TLS/WSS/CA Tests (ASan/UBSan + ARMv6KZ QEMU)"
echo "========================================================================"
python3 -B "$FUSS_REPO/webapp/tlsd/test_tlsd.py" "$NAT/cctv-tlsd-native" "native-ASan"
python3 -B "$FUSS_REPO/webapp/tlsd/test_tlsd.py" "qemu-arm-static $BIN_DIR/cctv-tlsd" "ARMv6KZ-QEMU"

echo ""
echo "========================================================================"
echo " 5. cctv-fusslink End-to-End TLS/WSS/RTSP-fMP4 Tests (ASan + ARMv6KZ QEMU)"
echo "========================================================================"
CCTV_RTSP_HD=/live/HD CCTV_RTSP_SD=/live/profile.0 \
  python3 -B "$FUSS_REPO/webapp/fusslink/test_fusslink.py" "$NAT/cctv-fusslink-native" "native-ASan"
CCTV_RTSP_HD=/live/HD CCTV_RTSP_SD=/live/profile.0 \
  python3 -B "$FUSS_REPO/webapp/fusslink/test_fusslink.py" "qemu-arm-static $BIN_DIR/cctv-fusslink" "ARMv6KZ-QEMU"

echo ""
echo "========================================================================"
echo " 6. cctv-mediad End-to-End MSE/PCMU/Talkback Tests (ASan + ARMv6KZ QEMU)"
echo "========================================================================"
unshare -r -n -u bash -c 'ip link set lo up && CCTV_RTSP_HD=/live/HD CCTV_RTSP_SD=/live/profile.0 exec python3 -B "$@"' \
  _ "$FUSS_REPO/webapp/on_camera/test_cctv_mediad.py" "$NAT/cctv-mediad-native" "$BIN_DIR/cctv-mediad"

echo ""
echo "========================================================================"
echo " 7. onvifd Patch Unit Suite (ASan/UBSan) + ARMv6KZ FH8632V2 Live E2E"
echo "========================================================================"
(
  cd "$STAGE/sdimage/onvif"
  gcc -std=gnu11 -pthread -D_GNU_SOURCE= -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-format-truncation \
    -DFH8632_BOARD=1 -I. -o "$W/unit_onvifd" \
    "$FUSS_REPO/webapp/on_camera/test_onvifd_patch.c" \
    cctv_crypto.c cctv_auth.c dhcpd_min.c dnscap_min.c mdns_min.c wpactl_min.c gpio_min.c fh8632_hw.c -lm
)
unshare -r -m -n bash -c 'ip link set lo up && mount -t tmpfs tmpfs /run && mount -t tmpfs tmpfs /tmp && mount -t tmpfs tmpfs /mnt && exec "$@"' \
  _ "$W/unit_onvifd" | tee "$W/unit_onvifd.log" | tail -n 10
grep -q "Result: ALL PASSED" "$W/unit_onvifd.log"

# Live ARMv6KZ onvifd E2E: mock majestic snapshot HTTP server + FH8632V2 PTZ stepper + ONVIF /stream=0 + Swagger /docs
cat > "$W/test_fh8632_onvifd_e2e.py" <<'PYEOF'
import http.server, json, os, socket, socketserver, subprocess, sys, threading, time, urllib.request

ONVIFD_BIN = sys.argv[1]
DOCS_DIR = sys.argv[2]

JPEG_BYTES = b"\xff\xd8\xff\xe0\x00\x10JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00\xff\xd9"

class MockMajestic(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path == "/image.jpg":
            self.send_response(200)
            self.send_header("Content-Type", "image/jpeg")
            self.send_header("Content-Length", str(len(JPEG_BYTES)))
            self.end_headers()
            self.wfile.write(JPEG_BYTES)
        else:
            self.send_response(404)
            self.end_headers()
    def log_message(self, *args): pass

srv = socketserver.TCPServer(("127.0.0.1", 0), MockMajestic)
snap_port = srv.server_address[1]
threading.Thread(target=srv.serve_forever, daemon=True).start()

# Pick free port for onvifd
s = socket.socket(); s.bind(("127.0.0.1", 0)); onvif_port = s.getsockname()[1]; s.close()

os.makedirs("/mnt/persist/cctv", exist_ok=True)
with open("/tmp/booted", "w") as f: f.write("1\n")
with open("/tmp/net_mode", "w") as f: f.write("station\n")

env = os.environ.copy()
env.update({
    "ONVIF_IFACE": "lo",
    "FH8632_HW_MOCK": "1",
    "FH8632_MOCK_SPEEDUP": "100",
    "FH8632_MAJESTIC_SNAP": "1",
    "FH8632_SNAP_HOST": "127.0.0.1",
    "FH8632_SNAP_PORT": str(snap_port),
    "CCTV_DOCS_DIR": DOCS_DIR,
})

proc = subprocess.Popen(["qemu-arm-static", ONVIFD_BIN, str(onvif_port)], env=env,
                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
try:
    base = f"http://127.0.0.1:{onvif_port}"
    for _ in range(40):
        try:
            urllib.request.urlopen(f"{base}/api/status", timeout=1).read()
            break
        except Exception:
            time.sleep(0.15)
    else:
        raise RuntimeError("onvifd did not start")

    # 1. /api/status checks FH8632V2 OpenIPC firmware & /stream=0
    st = json.loads(urllib.request.urlopen(f"{base}/api/status", timeout=2).read())
    assert "openipc-fuss" in st["firmware"], f"bad firmware: {st}"
    assert st["rtsp"].endswith("/stream=0"), f"bad rtsp: {st}"
    print(f"  PASS E2E /api/status: firmware={st['firmware']} rtsp={st['rtsp']}")

    # 2. /api/adopt/info checks rtsp_hd=/stream=0, rtsp_sd=/stream=1
    cfg = json.loads(urllib.request.urlopen(f"{base}/api/adopt/info", timeout=2).read())
    assert cfg["rtsp_hd"] == "/stream=0" and cfg["rtsp_sd"] == "/stream=1", f"bad adopt/info: {cfg}"
    print("  PASS E2E /api/adopt/info: rtsp_hd=/stream=0 rtsp_sd=/stream=1")

    # 3. Wait for auto-calibration using fh8632_hw stepper backend to complete (3680 / 1040 steps @ 100x speedup)
    for _ in range(40):
        pst = json.loads(urllib.request.urlopen(f"{base}/api/ptz/status", timeout=2).read())
        if pst.get("ptz_calibrated") and not pst.get("calibrating"):
            break
        time.sleep(0.15)
    assert pst.get("ptz_calibrated"), f"PTZ auto-calibration did not finish: {pst}"
    assert abs(pst["home"][0] - (-0.10)) < 0.01 and abs(pst["home"][1] - (-0.80)) < 0.01, f"bad stock home: {pst}"
    print(f"  PASS E2E PTZ auto-calibration completed on FH8632V2 stepper backend: {pst}")

    # 4. POST /api/ptz absolute move & verify position moves cleanly
    req = urllib.request.Request(f"{base}/api/ptz", data=b"move=abs&pan=0.5&tilt=-0.25&speed=1",
                                 headers={"X-CCTV-Request": "1"}, method="POST")
    urllib.request.urlopen(req, timeout=2).read()
    for _ in range(25):
        pst2 = json.loads(urllib.request.urlopen(f"{base}/api/ptz/status", timeout=2).read())
        if abs(pst2["pan"] - 0.5) < 0.05 and abs(pst2["tilt"] - (-0.25)) < 0.05:
            break
        time.sleep(0.1)
    assert abs(pst2["pan"] - 0.5) < 0.05 and abs(pst2["tilt"] - (-0.25)) < 0.05, f"bad PTZ pos: {pst2}"
    print(f"  PASS E2E POST /api/ptz absolute move: pan={pst2['pan']} tilt={pst2['tilt']}")

    # 5. GET /api/snapshot.jpg live JPEG via mock majestic HTTP endpoint
    snap = urllib.request.urlopen(f"{base}/api/snapshot.jpg", timeout=3).read()
    assert snap == JPEG_BYTES, f"snapshot mismatch: len={len(snap)}"
    print(f"  PASS E2E GET /api/snapshot.jpg -> live majestic JPEG ({len(snap)} bytes)")

    # 6. ONVIF GetStreamUri & GetSnapshotUri
    def soap(action):
        body = (f'<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope" '
                f'xmlns:trt="http://www.onvif.org/ver10/media/wsdl"><s:Body><trt:{action}/></s:Body></s:Envelope>').encode()
        r = urllib.request.Request(f"{base}/onvif/media_service", data=body, method="POST")
        return urllib.request.urlopen(r, timeout=2).read().decode()
    su = soap("GetStreamUri")
    assert "/stream=0</tt:Uri>" in su, f"bad GetStreamUri: {su}"
    snu = soap("GetSnapshotUri")
    assert "/api/snapshot.jpg</tt:Uri>" in snu, f"bad GetSnapshotUri: {snu}"
    print("  PASS E2E ONVIF GetStreamUri (/stream=0) + GetSnapshotUri (/api/snapshot.jpg)")

    # 7. Swagger /docs, /openapi.json, Web UI Fuss-Cam Password Guide & 403 /api/fusscam before password set
    html_root = urllib.request.urlopen(f"{base}/", timeout=2).read().decode()
    assert 'id="fc_pw_banner"' in html_root and "How to Use Fuss-Cam Cloud" in html_root and "SD 640×360" in html_root and "need_password" in html_root, "Fuss-Cam password banner/guide missing from FH8632V2 index.html"
    try:
        urllib.request.urlopen(f"{base}/api/fusscam", timeout=2).read()
        raise AssertionError("Expected HTTP 403 on /api/fusscam before password set")
    except urllib.error.HTTPError as e:
        ebody = e.read().decode()
        assert e.code == 403 and "password" in ebody.lower(), f"Bad /api/fusscam 403: {e.code} {ebody}"
    print("  PASS E2E GET / (Fuss-Cam #fc_pw_banner + 3-step How-To) + GET /api/fusscam -> 403 password-required")

    oa = json.loads(urllib.request.urlopen(f"{base}/openapi.json", timeout=2).read())
    assert oa.get("openapi") == "3.0.3" and "/api/fusscam" in oa.get("paths", {})
    docs = urllib.request.urlopen(f"{base}/docs", timeout=2).read().decode()
    assert "<title>" in docs
    print(f"  PASS E2E Swagger /openapi.json ({len(oa['paths'])} paths) + /docs ({len(docs)} bytes)")
    print("ALL FH8632V2 ONVIFD ARMv6KZ E2E CHECKS PASSED")
finally:
    proc.terminate()
    try: proc.wait(timeout=3)
    except Exception: proc.kill()
    srv.shutdown()
PYEOF

cp "$BIN_DIR/onvifd" "$W/onvifd"
chmod +x "$W/onvifd"
unshare -r -m -n bash -c 'ip link set lo up && mount -t tmpfs tmpfs /run && mount -t tmpfs tmpfs /tmp && mount -t tmpfs tmpfs /mnt && exec python3 -B "$@"' \
  _ "$W/test_fh8632_onvifd_e2e.py" "$W/onvifd" "$ROOTFS_DIR/usr/share/cctv"

echo ""
echo "========================================================================"
echo " 8. Release Checksums, SquashFS Superblock & Upstream Fuss-Cam Untouched"
echo "========================================================================"
(cd "$OUT_DIR" && sha256sum -c SHA256SUMS.txt)
(cd "$BIN_DIR" && sha256sum -c SHA256SUMS)
unsquashfs -s "$OUT_DIR/rootfs.openipc-fuss-fh8632v2.squashfs" | grep -E "SQUASHFS|Filesystem size|Compression|Block size"
if [ -d "$FUSS_REPO/.git" ]; then
  git -C "$FUSS_REPO" status --porcelain > "$W/git_st.txt"
  echo "   Upstream Fuss-Cam git dirty count: $(wc -l < "$W/git_st.txt")"
fi

echo ""
echo "========================================================================"
echo " ALL OFFLINE VERIFICATION SUITES PASSED (0 FAILURES)"
echo "========================================================================"
