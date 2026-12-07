#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""
apply_fh8632_patch.py - Surgical staging adapter for Fullhan FH8632V2 (OpenIPC fh8833v100).
Runs ONLY on a freshly staged copy of Fuss-Cam (never modifies the upstream checkout).
"""
import os
import sys

def replace_exact(path: str, old: str, new: str, label: str) -> None:
    with open(path, "r", encoding="utf-8", newline="") as f:
        data = f.read()
    cnt = data.count(old)
    if cnt != 1:
        raise RuntimeError(f"{path}: expected 1 match for [{label}], got {cnt}")
    data = data.replace(old, new, 1)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(data)
    print(f"  patched {os.path.basename(path)}: {label}")


def patch_cctv_mediad(path: str) -> None:
    # 1. Low-RAM tuning under -DCCTV_LOW_RAM=1 (for 36 MiB Linux RAM budget)
    replace_exact(
        path,
        """#define MAX_CLIENTS         12            /* connections, not yet upgraded ones included */
#define MAX_WS              10            /* upgraded ones: two slots stay free for new connections and /health */
#define MAX_WS_PER_IP       6
#define MAX_VIEWERS_PER_FEED 6
#define CLIENT_RX_MAX       8192
#define AU_MAX              ((1u << 20) + (64u << 10))   /* largest access unit: VF_RING_MAIN_MAXF + room */
#define AU_POOL_MAX         (4u << 20)    /* all access units alive (assembled, held, queued) */""",
        """#ifdef CCTV_LOW_RAM
#define MAX_CLIENTS         8             /* low-RAM profile for 36 MiB FH8632V2 (preserves 6 WS/IP parity) */
#define MAX_WS              6
#define MAX_WS_PER_IP       6
#define MAX_VIEWERS_PER_FEED 6
#define CLIENT_RX_MAX       8192
#define AU_MAX              ((1u << 20) + (64u << 10))
#define AU_POOL_MAX         (2u << 20)
#else
#define MAX_CLIENTS         12            /* connections, not yet upgraded ones included */
#define MAX_WS              10            /* upgraded ones: two slots stay free for new connections and /health */
#define MAX_WS_PER_IP       6
#define MAX_VIEWERS_PER_FEED 6
#define CLIENT_RX_MAX       8192
#define AU_MAX              ((1u << 20) + (64u << 10))   /* largest access unit: VF_RING_MAIN_MAXF + room */
#define AU_POOL_MAX         (4u << 20)    /* all access units alive (assembled, held, queued) */
#endif""",
        "low-RAM limits",
    )

    # 2. Configurable RTSP stream paths (FH8632V2 majestic defaults to /stream=0 & /stream=1, env-overridable)
    replace_exact(
        path,
        """static char g_rtsp_host[64]   = "127.0.0.1";
static int  g_rtsp_port       = 554;""",
        """static char g_rtsp_host[64]   = "127.0.0.1";
static int  g_rtsp_port       = 554;
#ifdef FH8632_BOARD
static char g_rtsp_hd_path[64] = "/stream=0";
static char g_rtsp_sd_path[64] = "/stream=1";
#else
static char g_rtsp_hd_path[64] = "/live/HD";
static char g_rtsp_sd_path[64] = "/live/profile.0";
#endif""",
        "configurable RTSP paths globals",
    )

    replace_exact(
        path,
        """    { .name = "sd",    .path = "/live/profile.0", .want_v = 1, .fd = -1, .audio_dbfs = -96.0 },
    { .name = "hd",    .path = "/live/HD",        .want_v = 1, .fd = -1, .audio_dbfs = -96.0 },
    { .name = "audio", .path = "/live/profile.0", .want_a = 1, .fd = -1, .audio_dbfs = -96.0 }""",
        """    { .name = "sd",    .path = g_rtsp_sd_path, .want_v = 1, .fd = -1, .audio_dbfs = -96.0 },
    { .name = "hd",    .path = g_rtsp_hd_path, .want_v = 1, .fd = -1, .audio_dbfs = -96.0 },
    { .name = "audio", .path = g_rtsp_sd_path, .want_a = 1, .fd = -1, .audio_dbfs = -96.0 }""",
        "g_feeds dynamic RTSP paths",
    )

    # Replace remaining hardcoded "/live/profile.0" in talkback with g_rtsp_sd_path
    with open(path, "r", encoding="utf-8", newline="") as f:
        data = f.read()
    old_td = '"TEARDOWN rtsp://%s:%d/live/profile.0 RTSP/1.0\\r\\nCSeq: %d\\r\\nSession: %s\\r\\n\\r\\n",\n                             g_rtsp_host, g_rtsp_port,'
    new_td = '"TEARDOWN rtsp://%s:%d%s RTSP/1.0\\r\\nCSeq: %d\\r\\nSession: %s\\r\\n\\r\\n",\n                             g_rtsp_host, g_rtsp_port, g_rtsp_sd_path,'
    if data.count(old_td) != 1:
        raise RuntimeError(f"{path}: TEARDOWN pattern count={data.count(old_td)}")
    data = data.replace(old_td, new_td, 1)
    rcnt = data.count('resolve_url("/live/profile.0",')
    if rcnt < 6:
        raise RuntimeError(f"{path}: unexpected resolve_url count={rcnt}")
    data = data.replace('resolve_url("/live/profile.0",', 'resolve_url(g_rtsp_sd_path,')
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(data)
    print(f"  patched cctv_mediad.c: {rcnt} talkback resolve_url + TEARDOWN -> g_rtsp_sd_path")

    # 3. Read CCTV_RTSP_HD / CCTV_RTSP_SD env overrides at start of main()
    replace_exact(
        path,
        """int main(int argc, char **argv) {
    int opt;""",
        """int main(int argc, char **argv) {
    const char *env_hd = getenv("CCTV_RTSP_HD");
    const char *env_sd = getenv("CCTV_RTSP_SD");
    if (env_hd && env_hd[0] == '/') snprintf(g_rtsp_hd_path, sizeof g_rtsp_hd_path, "%s", env_hd);
    if (env_sd && env_sd[0] == '/') snprintf(g_rtsp_sd_path, sizeof g_rtsp_sd_path, "%s", env_sd);
    int opt;""",
        "env RTSP overrides in main()",
    )

    # 4. Linux 3.0.8 PR_SET_NO_NEW_PRIVS EINVAL tolerance (keeps uid/gid/caps/rlimits strict!)
    replace_exact(
        path,
        """        syscall(SYS_capset, &h, d) != 0 || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 ||""",
        """        syscall(SYS_capset, &h, d) != 0 || (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 && errno != EINVAL) ||""",
        "Linux 3.0.8 PR_SET_NO_NEW_PRIVS EINVAL tolerance",
    )


def patch_cctv_fusslink(path: str) -> None:
    replace_exact(
        path,
        """    const char *path = !strcmp(stream_mode, "hd") ? "/live/HD" : "/live/profile.0";""",
        """    const char *env_hd = getenv("CCTV_RTSP_HD");
    const char *env_sd = getenv("CCTV_RTSP_SD");
#ifdef FH8632_BOARD
    const char *def_hd = "/stream=0", *def_sd = "/stream=1";
#else
    const char *def_hd = "/live/HD", *def_sd = "/live/profile.0";
#endif
    const char *path = !strcmp(stream_mode, "hd")
        ? ((env_hd && env_hd[0] == '/') ? env_hd : def_hd)
        : ((env_sd && env_sd[0] == '/') ? env_sd : def_sd);""",
        "configurable RTSP paths",
    )

    replace_exact(
        path,
        """    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return -1;""",
        """    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 && errno != EINVAL) return -1;""",
        "Linux 3.0.8 PR_SET_NO_NEW_PRIVS EINVAL tolerance",
    )


def patch_cctv_tlsd(path: str) -> None:
    replace_exact(
        path,
        """    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return -1;""",
        """    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 && errno != EINVAL) return -1;""",
        "Linux 3.0.8 PR_SET_NO_NEW_PRIVS EINVAL tolerance",
    )


def patch_gpio_min(path: str) -> None:
    # Fullhan Linux 3.0.8 exports /sys/class/gpio/GPIO<N> (uppercase), while tests use gpio<N>.
    replace_exact(
        path,
        """/* <root>/gpioN<leaf>; checks n */
static int gpio_path(char *out, int n, const char *leaf) {
    if (n < 0 || n > GPIO_MIN_MAX_NUM) { errno = EINVAL; return -1; }
    int w = snprintf(out, PATH_LEN, "%s/gpio%d%s", g_root, n, leaf);
    if (w < 0 || w >= PATH_LEN) { errno = ENAMETOOLONG; return -1; }
    return 0;
}""",
        """/* <root>/GPIO<n><leaf> (Fullhan) or <root>/gpio<n><leaf> (standard); checks n */
static int gpio_path(char *out, int n, const char *leaf) {
    if (n < 0 || n > GPIO_MIN_MAX_NUM) { errno = EINVAL; return -1; }
#ifdef FH8632_BOARD
    char probe[PATH_LEN];
    struct stat st;
    int pw = snprintf(probe, sizeof probe, "%s/GPIO%d", g_root, n);
    if (pw > 0 && pw < (int)sizeof probe && stat(probe, &st) == 0 && S_ISDIR(st.st_mode)) {
        int w = snprintf(out, PATH_LEN, "%s/GPIO%d%s", g_root, n, leaf);
        if (w < 0 || w >= PATH_LEN) { errno = ENAMETOOLONG; return -1; }
        return 0;
    }
#endif
    int w = snprintf(out, PATH_LEN, "%s/gpio%d%s", g_root, n, leaf);
    if (w < 0 || w >= PATH_LEN) { errno = ENAMETOOLONG; return -1; }
    return 0;
}""",
        "Fullhan uppercase GPIO<N> sysfs auto-detection",
    )


def patch_onvifd(path: str) -> None:
    # 1. Include fh8632_hw.h under FH8632_BOARD
    replace_exact(
        path,
        """#include "wpactl_min.h"
#include "web_assets.h\"""",
        """#include "wpactl_min.h"
#include "web_assets.h"
#ifdef FH8632_BOARD
#include "fh8632_hw.h"
#endif""",
        "include fh8632_hw.h",
    )

    # 2. Board-specific model, firmware, resolution, and GPIO pins
    replace_exact(
        path,
        """#define MODEL      "SWIFI-SE3KPT"
#define FIRMWARE   "cctv-sd v0.8\"""",
        """#ifdef FH8632_BOARD
#define MODEL      "FH8632V2-OPENIPC"
#define FIRMWARE   "openipc-fuss v1.0.3"
#ifndef main
#define BOARD_PLATFORM "fh8632v2-openipc"
#else
#define BOARD_PLATFORM "swann-se3kpt"
#endif
#else
#define MODEL      "SWIFI-SE3KPT"
#define FIRMWARE   "cctv-sd v0.8"
#define BOARD_PLATFORM "swann-se3kpt"
#endif""",
        "board model, firmware, and platform defines",
    )

    replace_exact(
        path,
        """#define GPIO_BUTTON   16
#define GPIO_LED_RED  19
#define GPIO_LED_BLUE 21""",
        """#ifdef FH8632_BOARD
#define GPIO_BUTTON   FH8632_GPIO_BUTTON
#define GPIO_LED_RED  FH8632_GPIO_ALARM_LED
#define GPIO_LED_BLUE FH8632_GPIO_WHITE_LED
#else
#define GPIO_BUTTON   16
#define GPIO_LED_RED  19
#define GPIO_LED_BLUE 21
#endif""",
        "board GPIO defines",
    )

    replace_exact(
        path,
        """#define WIDTH      960
#define HEIGHT     720
#define FPS        20
#define BITRATE    1536""",
        """#ifdef FH8632_BOARD
#define WIDTH      1920
#define HEIGHT     1080
#define FPS        20
#define BITRATE    2048
#else
#define WIDTH      960
#define HEIGHT     720
#define FPS        20
#define BITRATE    1536
#endif""",
        "1080p stream metadata",
    )

    # 3. PTZ travel spans, stock home/speed calibration defaults + fh8632_stepper backend
    replace_exact(
        path,
        """static double home_pos[2];""",
        """#ifdef FH8632_BOARD
static double home_pos[2] = { FH8632_HOME_PAN_NORM, FH8632_HOME_TILT_NORM };
#else
static double home_pos[2];
#endif""",
        "FH8632V2 stock default home position (def_x=55%, def_y=10%)",
    )

    replace_exact(
        path,
        """#define CAL_US        1500                         /* step period of the vendor calibration, us */""",
        """#ifdef FH8632_BOARD
#define CAL_US        FH8632_PAN_CAL_US            /* stock hw_ver[47]='9': 1250 us/half-step (10 ms/cycle) */
#else
#define CAL_US        1500                         /* step period of the vendor calibration, us */
#endif""",
        "FH8632V2 stock calibration step period (1250 us)",
    )

    replace_exact(
        path,
        """static struct axis g_pan = { DEV_PAN, &cfg_pan_invert, &cfg_pan_range, 4096, 0, 0, 0, 0 };
static struct axis g_tilt = { DEV_TILT, &cfg_tilt_invert, &cfg_tilt_range, 896, 0, 0, 0, 0 };""",
        """#ifdef FH8632_BOARD
static struct axis g_pan = { DEV_PAN, &cfg_pan_invert, &cfg_pan_range, FH8632_PAN_TOTAL_STEPS, 0, 0, 0, 0 };
static struct axis g_tilt = { DEV_TILT, &cfg_tilt_invert, &cfg_tilt_range, FH8632_TILT_TOTAL_STEPS, 0, 0, 0, 0 };
#else
static struct axis g_pan = { DEV_PAN, &cfg_pan_invert, &cfg_pan_range, 4096, 0, 0, 0, 0 };
static struct axis g_tilt = { DEV_TILT, &cfg_tilt_invert, &cfg_tilt_range, 896, 0, 0, 0, 0 };
#endif""",
        "FH8632V2 PTZ travel spans (3680 / 1040)",
    )

    replace_exact(
        path,
        """static int axis_read(struct axis *a) {
    char b[256], st[16] = "";
    if (read_file(a->dev, b, sizeof b) <= 0) return 0;
    if (sscanf(b, "pos: %ld, status: %15[a-z], limits: [%ld, %ld]", &a->pos, st, &a->min, &a->max) < 2) return 0;
    a->moving = !strcmp(st, "moving");
    return 1;
}

static int axis_write(struct axis *a, const char *cmd) {
    int fd = open(a->dev, O_WRONLY);
    if (fd < 0) return 0;
    ssize_t w = write(fd, cmd, strlen(cmd));
    close(fd);
    return w == (ssize_t)strlen(cmd);
}""",
        """static int axis_read(struct axis *a) {
    char b[256], st[16] = "";
#ifdef FH8632_BOARD
    if (!strncmp(a->dev, "/dev/stepper", 12)) {
        if (fh8632_stepper_read(a->dev, b, sizeof b) == 0) return 0;
    } else
#endif
    if (read_file(a->dev, b, sizeof b) <= 0) return 0;
    if (sscanf(b, "pos: %ld, status: %15[a-z], limits: [%ld, %ld]", &a->pos, st, &a->min, &a->max) < 2) return 0;
    a->moving = !strcmp(st, "moving");
    return 1;
}

static int axis_write(struct axis *a, const char *cmd) {
#ifdef FH8632_BOARD
    if (!strncmp(a->dev, "/dev/stepper", 12)) return fh8632_stepper_write(a->dev, cmd);
#endif
    int fd = open(a->dev, O_WRONLY);
    if (fd < 0) return 0;
    ssize_t w = write(fd, cmd, strlen(cmd));
    close(fd);
    return w == (ssize_t)strlen(cmd);
}""",
        "FH8632V2 stepper backend hook",
    )

    replace_exact(
        path,
        """    cal_note("calibrated in %.1f s (pan -2048..2048, tilt -448..448 steps) - now to %s (%.3f, %.3f)",
             (double)cal_last_ms / 1000.0, to, x, y);""",
        """    cal_note("calibrated in %.1f s (pan -%ld..%ld, tilt -%ld..%ld steps) - now to %s (%.3f, %.3f)",
             (double)cal_last_ms / 1000.0, g_pan.total / 2, g_pan.total / 2, g_tilt.total / 2, g_tilt.total / 2, to, x, y);""",
        "dynamic calibration span log",
    )

    # 4. Live OpenIPC majestic JPEG snapshot hook (preserves VFR1 ring first for test_onvifd_patch.c!)
    replace_exact(
        path,
        """static int vf_snap_available(void) { return access("/run/vf/ring/snap.jpg", R_OK) == 0; }""",
        """#ifdef FH8632_BOARD
static int fh8632_majestic_snap_ready(void) {
    const char *e = getenv("FH8632_MAJESTIC_SNAP");
    return (e && !strcmp(e, "1")) || access("/run/majestic.pid", F_OK) == 0;
}
static int vf_snap_available(void) {
    return access("/run/vf/ring/snap.jpg", R_OK) == 0 || fh8632_majestic_snap_ready();
}
#else
static int vf_snap_available(void) { return access("/run/vf/ring/snap.jpg", R_OK) == 0; }
#endif""",
        "majestic snapshot availability check",
    )

    replace_exact(
        path,
        """    int rfd = open(VF_SNAP_RING, O_RDONLY | O_CLOEXEC);
    if (rfd < 0) { json_err(fd, 503, "no hardware snapshot available (enable jpeg.fps on vf stack)"); return; }""",
        """    int rfd = open(VF_SNAP_RING, O_RDONLY | O_CLOEXEC);
    if (rfd < 0) {
#ifdef FH8632_BOARD
        if (fh8632_majestic_snap_ready()) {
            if (t0 < next_at) { json_err(fd, 503, "too many snapshots - try again in a moment"); return; }
            next_at = t0 + SNAP_GAP_MS;
            uint8_t *jpg = malloc(FH8632_SNAP_MAX_BYTES);
            if (!jpg) { json_err(fd, 503, "out of memory"); return; }
            size_t slen = 0;
            if (fh8632_fetch_majestic_jpeg(jpg, FH8632_SNAP_MAX_BYTES, &slen, 1200) != 0) {
                free(jpg);
                json_err(fd, 503, "majestic snapshot unavailable");
                return;
            }
            struct timeval tv = { 0, 500000 };
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
            http_send_ms = SNAP_SEND_MS;
            http_send(fd, 200, "image/jpeg", NULL, (const char *)jpg, slen);
            http_send_ms = HTTP_SEND_MAX_MS;
            free(jpg);
            if (now_ms() - t0 > 1000) next_at = now_ms() + SNAP_REST_MS;
            return;
        }
#endif
        json_err(fd, 503, "no hardware snapshot available (enable jpeg.fps on vf stack)");
        return;
    }""",
        "majestic live JPEG snapshot handler",
    )

    # 5. OpenIPC majestic RTSP paths in ONVIF GetStreamUri and JSON status under FH8632_BOARD
    replace_exact(
        path,
        """    } else if (!strcmp(A, "GetStreamUri")) {
        bprintf(b, "<trt:GetStreamUriResponse><trt:MediaUri><tt:Uri>rtsp://%s:%d/live/profile.%d</tt:Uri>"
                   "<tt:InvalidAfterConnect>false</tt:InvalidAfterConnect><tt:InvalidAfterReboot>false</tt:InvalidAfterReboot>"
                   "<tt:Timeout>PT0S</tt:Timeout></trt:MediaUri></trt:GetStreamUriResponse>",
                ip, RTSP_PORT, profile_index(body));""",
        """    } else if (!strcmp(A, "GetStreamUri")) {
#ifdef FH8632_BOARD
        bprintf(b, "<trt:GetStreamUriResponse><trt:MediaUri><tt:Uri>rtsp://%s:%d/stream=%d</tt:Uri>"
                   "<tt:InvalidAfterConnect>false</tt:InvalidAfterConnect><tt:InvalidAfterReboot>false</tt:InvalidAfterReboot>"
                   "<tt:Timeout>PT0S</tt:Timeout></trt:MediaUri></trt:GetStreamUriResponse>",
                ip, RTSP_PORT, profile_index(body));
#else
        bprintf(b, "<trt:GetStreamUriResponse><trt:MediaUri><tt:Uri>rtsp://%s:%d/live/profile.%d</tt:Uri>"
                   "<tt:InvalidAfterConnect>false</tt:InvalidAfterConnect><tt:InvalidAfterReboot>false</tt:InvalidAfterReboot>"
                   "<tt:Timeout>PT0S</tt:Timeout></trt:MediaUri></trt:GetStreamUriResponse>",
                ip, RTSP_PORT, profile_index(body));
#endif""",
        "ONVIF GetStreamUri /stream=0|1",
    )

    replace_exact(
        path,
        r'    bprintf(b, ",\"pan_invert\":%d,\"tilt_invert\":%d,\"rtsp\":\"rtsp://%s:%d/live/profile.0\",\"firmware\":\"" FIRMWARE "\","',
        '#ifdef FH8632_BOARD\n'
        r'    bprintf(b, ",\"pan_invert\":%d,\"tilt_invert\":%d,\"rtsp\":\"rtsp://%s:%d/stream=0\",\"firmware\":\"" FIRMWARE "\","' '\n'
        '#else\n'
        r'    bprintf(b, ",\"pan_invert\":%d,\"tilt_invert\":%d,\"rtsp\":\"rtsp://%s:%d/live/profile.0\",\"firmware\":\"" FIRMWARE "\","' '\n'
        '#endif',
        "status JSON rtsp URI",
    )

    replace_exact(
        path,
        r'    bprintf(b, ",\"password_set\":%s,\"rtsp_hd\":\"/live/HD\",\"rtsp_sd\":\"/live/profile.0\","',
        '#ifdef FH8632_BOARD\n'
        r'    bprintf(b, ",\"password_set\":%s,\"rtsp_hd\":\"/stream=0\",\"rtsp_sd\":\"/stream=1\","' '\n'
        '#else\n'
        r'    bprintf(b, ",\"password_set\":%s,\"rtsp_hd\":\"/live/HD\",\"rtsp_sd\":\"/live/profile.0\","' '\n'
        '#endif',
        "config JSON rtsp_hd/rtsp_sd",
    )

    # 6. Linux 3.0.8 MemAvailable fallback, majestic process status, live FH8632 stepper telemetry in /api/debug
    replace_exact(
        path,
        """    read_file(DEV_PAN, s0, sizeof s0);
    read_file(DEV_TILT, s1, sizeof s1);
    utc_str(time(NULL), ts, sizeof ts);
    long memfree = 0, memavail = 0;
    char *m;
    if ((m = strstr(mem, "MemFree:"))) memfree = atol(m + 8);
    if ((m = strstr(mem, "MemAvailable:"))) memavail = atol(m + 13);""",
        """#ifdef FH8632_BOARD
    if (!strncmp(DEV_PAN, "/dev/stepper", 12)) fh8632_stepper_read(DEV_PAN, s0, sizeof s0);
    else read_file(DEV_PAN, s0, sizeof s0);
    if (!strncmp(DEV_TILT, "/dev/stepper", 12)) fh8632_stepper_read(DEV_TILT, s1, sizeof s1);
    else read_file(DEV_TILT, s1, sizeof s1);
#else
    read_file(DEV_PAN, s0, sizeof s0);
    read_file(DEV_TILT, s1, sizeof s1);
#endif
    utc_str(time(NULL), ts, sizeof ts);
    long memfree = 0, memavail = 0;
    char *m;
    if ((m = strstr(mem, "MemFree:"))) memfree = atol(m + 8);
    if ((m = strstr(mem, "MemAvailable:"))) memavail = atol(m + 13);
    if (memavail == 0 && memfree > 0) {
        long bufs = 0, cached = 0;
        if ((m = strstr(mem, "Buffers:"))) bufs = atol(m + 8);
        if ((m = strstr(mem, "\\nCached:"))) cached = atol(m + 8);
        memavail = memfree + bufs + cached;
    }""",
        "Linux 3.0.8 memavail fallback & FH8632 stepper telemetry in /api/debug",
    )

    replace_exact(
        path,
        """               "\\"processes\\":{\\"vendor_app\\":%s,\\"vf_capture\\":%s,\\"vf_rtspd\\":%s,\\"wpa_supplicant\\":%s,"
               "\\"udhcpc\\":%s},\\"stepper_pan\\":", memfree, memavail, ip, g_mac, quality, level, rssi, speed,
            proc_running("swann_2505ac") ? "true" : "false", proc_running("vf-capture") ? "true" : "false",
            proc_running("vf-rtspd") ? "true" : "false", proc_running("wpa_supplicant") ? "true" : "false",
            proc_running("udhcpc") ? "true" : "false");""",
        """               "\\"processes\\":{\\"vendor_app\\":%s,\\"vf_capture\\":%s,\\"vf_rtspd\\":%s,\\"majestic\\":%s,\\"wpa_supplicant\\":%s,"
               "\\"udhcpc\\":%s},\\"stepper_pan\\":", memfree, memavail, ip, g_mac, quality, level, rssi, speed,
            proc_running("swann_2505ac") ? "true" : "false", proc_running("vf-capture") ? "true" : "false",
            proc_running("vf-rtspd") ? "true" : "false", proc_running("majestic") ? "true" : "false",
            proc_running("wpa_supplicant") ? "true" : "false", proc_running("udhcpc") ? "true" : "false");""",
        "report majestic running status in /api/debug",
    )

    # 7. Accurate platform identifier in adopt_info_json & ota_status_json
    replace_exact(
        path,
        '    bprintf(b, "{\\"model\\":\\"" MODEL "\\",\\"platform\\":\\"swann-se3kpt\\",\\"firmware\\":\\"" FIRMWARE "\\",\\"fw_version\\":");',
        '    bprintf(b, "{\\"model\\":\\"" MODEL "\\",\\"platform\\":\\"" BOARD_PLATFORM "\\",\\"firmware\\":\\"" FIRMWARE "\\",\\"fw_version\\":");',
        "adopt_info_json platform",
    )
    replace_exact(
        path,
        '               "\\"platform\\":\\"swann-se3kpt\\",\\"ota_mode\\":\\"readonly\\",\\"max_ota_bytes\\":0,\\"fw_version\\":");',
        '               "\\"platform\\":\\"" BOARD_PLATFORM "\\",\\"ota_mode\\":\\"readonly\\",\\"max_ota_bytes\\":0,\\"fw_version\\":");',
        "ota_status_json platform",
    )

    # 8. Clean SIGTERM + pre-reboot magic-close ('V') on fh_wdt so clean reboots are not ambushed
    #    after ~2 s (fh_wdt_release deletes its software keepalive timer on unexpected close, cutting
    #    off rcK/JFFS2 flush and ssv6x5x USB jump-to-ROM reboot notifier). Crashes/hangs/SIGKILL/RTSP
    #    starvation never write 'V' and still trigger hardware watchdog reset!
    replace_exact(
        path,
        "int main(int argc, char **argv) {\n    signal(SIGPIPE, SIG_IGN);",
        """#ifdef FH8632_BOARD
static volatile sig_atomic_t g_fh_sigterm = 0;
static void fh_on_sigterm(int sig) { (void)sig; g_fh_sigterm = 1; }
static void fh_wdt_disarm_clean(void) {
    if (wdt_fd >= 0) {
        const char v = 'V';
        if (write(wdt_fd, &v, 1) < 0) {}
        close(wdt_fd);
        wdt_fd = -1;
    }
}
#endif

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
#ifdef FH8632_BOARD
    {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = fh_on_sigterm;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0; /* omit SA_RESTART so poll()/select() wakes up immediately */
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);
    }
#endif""",
        "install clean SIGTERM/SIGINT magic-close watchdog disarm under FH8632_BOARD",
    )
    replace_exact(
        path,
        "    for (;;) {\n        ms_t now = now_ms();",
        """    for (;;) {
#ifdef FH8632_BOARD
        if (g_fh_sigterm) {
            fh_wdt_disarm_clean();
            _exit(0);
        }
#endif
        ms_t now = now_ms();""",
        "check g_fh_sigterm in main loop",
    )
    replace_exact(
        path,
        """            logmsg("reboot requested - rebooting");
            persist_sync();                             /* BusyBox reboot syncs everything itself */
            if (system("reboot") != 0) logmsg("reboot command failed");""",
        """            logmsg("reboot requested - rebooting");
            persist_sync();                             /* BusyBox reboot syncs everything itself */
#ifdef FH8632_BOARD
            fh_wdt_disarm_clean();
#endif
            if (system("reboot") != 0) logmsg("reboot command failed");""",
        "disarm fh_wdt cleanly right before reboot",
    )


def patch_frontend_web(index_path: str) -> None:
    """Tailor staged Fuss-Cam Web UI (index.html) to Xiaoyi FH8632V2 + OpenIPC hardware."""
    # 1. Branding & 16:9 aspect ratio (MIS2008 1920x1080 / 640x360)
    replace_exact(index_path, "<title>cctv-sd camera</title>", "<title>OpenIPC FH8632V2 · Fuss-Cam</title>", "page title")
    replace_exact(index_path, "aspect-ratio:4/3;", "aspect-ratio:16/9;", "16:9 video stage aspect ratio")
    replace_exact(index_path, 'id="side_name" style="font-size:15px;font-weight:600">cctv-sd</p>', 'id="side_name" style="font-size:15px;font-weight:600">FH8632V2</p>', "sidebar default name")
    replace_exact(index_path, 'overflow-wrap:anywhere">cctv-sd camera</h1>', 'overflow-wrap:anywhere">FH8632V2 OpenIPC</h1>', "header default name")
    replace_exact(index_path, '<video id="lvid" width="960" height="720" autoplay muted playsinline></video>', '<video id="lvid" width="1920" height="1080" autoplay muted playsinline></video>', "1080p video tag dimensions")
    replace_exact(index_path, '<button id="msd" type="button" aria-pressed="true">View 960×720</button>', '<button id="msd" type="button" aria-pressed="true">SD 640×360</button>', "SD button label")
    replace_exact(index_path, '<button id="mhd" type="button" aria-pressed="false">Detail HD</button>', '<button id="mhd" type="button" aria-pressed="false">HD 1920×1080</button>', "HD button label")
    replace_exact(index_path, "vNote('Connecting to ' + (sMode === 'hd' ? 'HD' : '960×720') + '…');", "vNote('Connecting to ' + (sMode === 'hd' ? 'HD 1080p' : 'SD 360p') + '…');", "connecting banner label")

    # 2. Video streams card + exact /stream=1 (SD) and /stream=0 (HD) RTSP URLs
    replace_exact(index_path, '<h2 class="hdr">Video streams &amp; Non-Vendor Endpoints</h2>', '<h2 class="hdr">Video Streams &amp; OpenIPC Endpoints</h2>', "streams heading")
    replace_exact(index_path, '<p class="title">Viewing · 960 × 720</p>', '<p class="title">SD Stream · 640 × 360</p>', "SD RTSP title")
    replace_exact(index_path, '<p class="title">Detail · HD</p>', '<p class="title">HD Stream · 1920 × 1080</p>', "HD RTSP title")
    replace_exact(index_path, '<p class="title">JPEG Snapshot (vf stack)</p>', '<p class="title">JPEG Snapshot (1920 × 1080)</p>', "snapshot title")
    replace_exact(
        index_path,
        """  const name = s.name || 'cctv-sd';
  $('cam_name').textContent = name; $('side_name').textContent = name;
  document.title = name + ' · cctv-sd camera';
  $('rtsp').textContent = s.rtsp || '';
  $('rtsp_hd').textContent = (s.rtsp || '').replace(/live\\/profile\\.\\d+$/, 'live/HD');""",
        """  const name = s.name || 'fh8632-cam';
  $('cam_name').textContent = name; $('side_name').textContent = name;
  document.title = name + ' · FH8632V2';
  $('rtsp').textContent = (s.rtsp || '').replace(/stream=0$/, 'stream=1');
  $('rtsp_hd').textContent = s.rtsp || '';""",
        "accurate /stream=1 (SD) & /stream=0 (HD) RTSP URLs",
    )

    # 3. Hide Swann Anyka-only VF / Raw Open-ISP nav items, Smart features card, and A/B OTA card
    replace_exact(index_path, '<a class="nav" href="#vf" data-route="vf">', '<a class="nav" href="#vf" data-route="vf" hidden>', "hide Swann VF sidebar tab")
    replace_exact(index_path, '<a class="tab" href="#vf" data-route="vf">', '<a class="tab" href="#vf" data-route="vf" hidden>', "hide Swann VF mobile tab")
    replace_exact(
        index_path,
        '      <section>\n        <h2 class="hdr">Smart features &amp; Detected now</h2>',
        '      <section hidden>\n        <h2 class="hdr">Smart features &amp; Detected now</h2>',
        "hide Swann vendor-app AI switches",
    )
    replace_exact(
        index_path,
        '<option value="auto">onvifd (auto)</option><option value="app">vendor app (app)</option><option value="off">disabled (off)</option>',
        '<option value="auto">Auto at boot (onvifd)</option><option value="off">Disabled (off)</option>',
        "remove vendor app option from boot PTZ calibration",
    )
    replace_exact(
        index_path,
        '<option value="sd">View 960×720 (Recommended)</option>\n              <option value="hd">Detail HD (2304×1728)</option>',
        '<option value="sd">SD 640×360 (Recommended)</option>\n              <option value="hd">HD 1920×1080 (Full HD)</option>',
        "Fuss-Cam Cloud proxy stream options",
    )
    replace_exact(
        index_path,
        '<p><b>2. Choose Server &amp; Stream:</b> Keep <code>https://fuss-cam.us</code>, select <b>View 960×720</b> or <b>Detail HD (2304×1728)</b>, and enter a Cloud label.</p>',
        '<p><b>2. Choose Server &amp; Stream:</b> Keep <code>https://fuss-cam.us</code>, select <b>SD 640×360</b> or <b>HD 1920×1080</b>, and enter a Cloud label.</p>',
        "Fuss-Cam Cloud 3-step How-To stream labels",
    )
    replace_exact(
        index_path,
        '<p class="foot">The name also works as <b id="name_local">name.local</b> and in the router’s device list (letters, digits and -). The label (up to 24 characters) shows at the bottom left of the video. Changing the label or the time zone restarts the video for about a minute.</p>',
        '<p class="foot">The name also works as <b id="name_local">name.local</b> and in the router’s device list (letters, digits and -).</p>',
        "clean camera settings footnote",
    )
    replace_exact(
        index_path,
        '<section><h2 class="hdr">This camera</h2><div class="group">\n        <div class="cell"><p class="lbl grow">Firmware</p><p id="fw" style="color:var(--sub)">–</p></div>',
        '<section><h2 class="hdr">This camera</h2><div class="group">\n        <div class="cell"><p class="lbl grow">Hardware</p><p style="color:var(--sub)">FH8632V2 · MIS2008 1080p · SSV6006C · XM25QH64C 8 MiB</p></div>\n        <div class="cell"><p class="lbl grow">Firmware</p><p id="fw" style="color:var(--sub)">–</p></div>',
        "show FH8632V2 hardware specs on System page",
    )
    replace_exact(
        index_path,
        '<p class="foot">Point any AI agent, MCP bridge, or Swagger client at <b>/openapi.json</b> to discover PTZ, live video/audio/talk, watermark, VF ISP, Raw Open-ISP, NVR adoption, and OTA controls automatically.</p>',
        '<p class="foot">Point any AI agent, MCP bridge, or Swagger client at <b>/openapi.json</b> to discover PTZ, live video/audio/talk, snapshots, NVR adoption, and system controls automatically.</p>',
        "clean Swagger description",
    )
    replace_exact(
        index_path,
        '<section><h2 class="hdr">A/B read-only SquashFS &amp; Wi-Fi OTA</h2>',
        '<section hidden><h2 class="hdr">A/B read-only SquashFS &amp; Wi-Fi OTA</h2>',
        "hide Swann 16 MiB dual-slot A/B OTA card",
    )

    # 4. Debug -> Health Video app check supports OpenIPC majestic
    replace_exact(
        index_path,
        "    ['Video app', pr.vendor_app ? okv(true, 'running (vendor)', '') : (pr.vf_capture || pr.vf_rtspd) ? okv(pr.vf_capture && pr.vf_rtspd, 'running (vf-capture + vf-rtspd)', (pr.vf_capture ? 'vf-capture up' : 'vf-capture stopped') + ' · ' + (pr.vf_rtspd ? 'vf-rtspd up' : 'vf-rtspd stopped')) : okv(false, '', 'NOT running')],",
        "    ['Video app', pr.majestic ? okv(true, 'running (OpenIPC majestic)', '') : pr.vendor_app ? okv(true, 'running (vendor)', '') : (pr.vf_capture || pr.vf_rtspd) ? okv(pr.vf_capture && pr.vf_rtspd, 'running (vf-capture + vf-rtspd)', (pr.vf_capture ? 'vf-capture up' : 'vf-capture stopped') + ' · ' + (pr.vf_rtspd ? 'vf-rtspd up' : 'vf-rtspd stopped')) : okv(false, '', 'NOT running')],",
        "show OpenIPC majestic running in Debug -> Health",
    )


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} <staged_fuss_build_dir>", file=sys.stderr)
        return 2
    root = sys.argv[1]
    patch_cctv_mediad(os.path.join(root, "webapp/on_camera/cctv_mediad.c"))
    patch_cctv_fusslink(os.path.join(root, "webapp/fusslink/cctv_fusslink.c"))
    patch_cctv_tlsd(os.path.join(root, "webapp/tlsd/cctv_tlsd.c"))
    patch_gpio_min(os.path.join(root, "sdimage/onvif/gpio_min.c"))
    patch_onvifd(os.path.join(root, "sdimage/onvif/onvifd.c"))
    patch_frontend_web(os.path.join(root, "sdimage/onvif/web/index.html"))
    print("ALL FH8632V2 STAGING PATCHES APPLIED CLEANLY")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
