/* SPDX-License-Identifier: MIT */
/*
 * fh8632_hw.c - Fullhan FH8632V2 (OpenIPC fh8833v100) PTZ, GPIO, and snapshot backend
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "fh8632_hw.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Fullhan pwmv2-fullhan.h UAPI definitions (matching OpenIPC linux/drivers/pwm/pwmv2-fullhan.h) */
#define FH_PWM_DEV_PATH              "/dev/fh_pwm"
#define FH_PWM_IOCTL_MAGIC           'p'
#define FH_IOCTL_DISABLE_PWM         _IOWR(FH_PWM_IOCTL_MAGIC, 1, uint32_t)
#define FH_IOCTL_SET_PWM_DUTY_CYCLE  _IOWR(FH_PWM_IOCTL_MAGIC, 2, uint32_t)
#define FH_IOCTL_GET_PWM_DUTY_CYCLE  _IOWR(FH_PWM_IOCTL_MAGIC, 3, uint32_t)
#define FH_IOCTL_ENABLE_MUL_PWM      _IOWR(FH_PWM_IOCTL_MAGIC, 6, uint32_t)

#define FH_PWM_STOPLVL_LOW           0x0u
#define FH_PWM_STOPCTRL_AFTERFINISH  0x00u
#define FH_PWM_STOPCTRL_ATONCE       0x10u

/* 4-phase quadrature stepper channels verified from FH8632V2 dmesg + pwmv2-fullhan.ko */
static const int k_pwm_channels[4] = { 1, 2, 4, 5 };
#define FH_PWM_STEPPER_MASK          ((1u << 1) | (1u << 2) | (1u << 4) | (1u << 5))

struct fh_pwm_config_uapi {
    unsigned int period_ns;
    unsigned int duty_ns;
    unsigned int pulses;
    unsigned int stop;
    unsigned int delay_ns;
    unsigned int phase_ns;
    unsigned int percent;
    unsigned int finish_once;
    unsigned int finish_all;
};

struct fh_pwm_status_uapi {
    unsigned int done_cnt;
    unsigned int total_cnt;
    unsigned int busy;
    unsigned int error;
};

/*
 * Exact ARM32 UP (!CONFIG_SMP) kernel layout of struct fh_pwm_chip_data (72 bytes):
 *   id (4) + config (36) + status (16) + wait_queue_head_t wait_done (8) + 2 kernel callbacks (8).
 */
struct fh_pwm_chip_data_uapi {
    int id;
    struct fh_pwm_config_uapi config;
    struct fh_pwm_status_uapi status;
    uint32_t wait_done_pad[2];
    uint32_t finishall_callback;
    uint32_t finishonce_callback;
};
_Static_assert(sizeof(struct fh_pwm_chip_data_uapi) == 72, "pwmv2-fullhan.h 72-byte ARM32 UAPI ABI");

static int64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

/* ================================================================ Sysfs GPIO */

static const char *gpio_sysfs_root(void) {
    const char *env = getenv("FH8632_GPIO_ROOT");
    return (env && env[0]) ? env : "/sys/class/gpio";
}

static int write_text_file(const char *path, const char *txt) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t len = strlen(txt);
    size_t off = 0;
    int e = 0;
    while (off < len) {
        ssize_t w = write(fd, txt + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            e = errno;
            break;
        }
        if (w == 0) { e = EIO; break; }
        off += (size_t)w;
    }
    close(fd);
    if (off != len) { errno = e; return -1; }
    return 0;
}

static int resolve_gpio_dir(int gpio, char *dir_out, size_t sz) {
    if (gpio < 0 || gpio > 127) { errno = EINVAL; return -1; }
    const char *root = gpio_sysfs_root();
    struct stat st;
    int n;

    n = snprintf(dir_out, sz, "%s/GPIO%d", root, gpio);
    if (n < 0 || (size_t)n >= sz) { errno = ENAMETOOLONG; return -1; }
    if (stat(dir_out, &st) == 0 && S_ISDIR(st.st_mode)) return 0;

    n = snprintf(dir_out, sz, "%s/gpio%d", root, gpio);
    if (n < 0 || (size_t)n >= sz) { errno = ENAMETOOLONG; return -1; }
    if (stat(dir_out, &st) == 0 && S_ISDIR(st.st_mode)) return 0;

    /* Try exporting via sysfs */
    char exp_path[192], num_str[16];
    n = snprintf(exp_path, sizeof exp_path, "%s/export", root);
    if (n < 0 || (size_t)n >= sizeof exp_path) { errno = ENAMETOOLONG; return -1; }
    snprintf(num_str, sizeof num_str, "%d", gpio);
    (void)write_text_file(exp_path, num_str);

    n = snprintf(dir_out, sz, "%s/GPIO%d", root, gpio);
    if (n < 0 || (size_t)n >= sz) { errno = ENAMETOOLONG; return -1; }
    if (stat(dir_out, &st) == 0 && S_ISDIR(st.st_mode)) return 0;

    n = snprintf(dir_out, sz, "%s/gpio%d", root, gpio);
    if (n < 0 || (size_t)n >= sz) { errno = ENAMETOOLONG; return -1; }
    if (stat(dir_out, &st) == 0 && S_ISDIR(st.st_mode)) return 0;

    errno = ENOENT;
    return -1;
}

int fh8632_gpio_write(int gpio, int val) {
    char dir[192], path[224];
    if (resolve_gpio_dir(gpio, dir, sizeof dir) != 0) return -1;

    int n = snprintf(path, sizeof path, "%s/direction", dir);
    if (n < 0 || (size_t)n >= sizeof path) { errno = ENAMETOOLONG; return -1; }
    if (write_text_file(path, val ? "high" : "low") != 0) {
        if (write_text_file(path, "out") != 0) return -1;
    }
    n = snprintf(path, sizeof path, "%s/value", dir);
    if (n < 0 || (size_t)n >= sizeof path) { errno = ENAMETOOLONG; return -1; }
    return write_text_file(path, val ? "1" : "0");
}

int fh8632_gpio_read(int gpio, int *val_out) {
    if (!val_out) { errno = EINVAL; return -1; }
    char dir[192], path[224];
    if (resolve_gpio_dir(gpio, dir, sizeof dir) != 0) return -1;

    int n = snprintf(path, sizeof path, "%s/value", dir);
    if (n < 0 || (size_t)n >= sizeof path) { errno = ENAMETOOLONG; return -1; }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    char buf[16];
    ssize_t r;
    do {
        r = read(fd, buf, sizeof buf - 1);
    } while (r < 0 && errno == EINTR);
    int e = errno;
    close(fd);
    errno = e;
    if (r <= 0) return -1;
    buf[r] = 0;
    *val_out = (buf[0] == '1') ? 1 : 0;
    return 0;
}

int fh8632_ircut_set(int night_mode) {
    int rc = 0;
    if (night_mode) {
        if (fh8632_gpio_write(FH8632_GPIO_IRCUT_A, 1) != 0) rc = -1;
        if (fh8632_gpio_write(FH8632_GPIO_IRCUT_B, 0) != 0) rc = -1;
    } else {
        if (fh8632_gpio_write(FH8632_GPIO_IRCUT_A, 0) != 0) rc = -1;
        if (fh8632_gpio_write(FH8632_GPIO_IRCUT_B, 1) != 0) rc = -1;
    }
    struct timespec req = { 0, 120 * 1000 * 1000L }, rem = { 0, 0 };
    while (nanosleep(&req, &rem) < 0 && errno == EINTR) req = rem;
    (void)fh8632_gpio_write(FH8632_GPIO_IRCUT_A, 0);
    (void)fh8632_gpio_write(FH8632_GPIO_IRCUT_B, 0);
    return rc;
}

/* ================================================================ Stepper / PTZ */

#define STEP_UNLIM_MIN (-2147483647L - 1L)
#define STEP_UNLIM_MAX ( 2147483647L)
#define STEP_US_MIN    500u
#define STEP_US_MAX    20000u

struct stepper_axis {
    long pos;
    long min_lim;
    long max_lim;
    int  has_limits;

    int  moving;       /* 1 if active on hardware or queued waiting for mux */
    int  active_hw;    /* 1 if currently owning /dev/fh_pwm */
    int  queued;       /* 1 if waiting for the other axis to release /dev/fh_pwm */

    long start_pos;
    long target_pos;
    long pending_steps;
    unsigned period_us;
    int64_t start_ms;
    int64_t end_ms;
};

/* index 0 = tilt (/dev/stepper0), index 1 = pan (/dev/stepper1) */
static struct stepper_axis g_axes[2] = {
    { .min_lim = STEP_UNLIM_MIN, .max_lim = STEP_UNLIM_MAX },
    { .min_lim = STEP_UNLIM_MIN, .max_lim = STEP_UNLIM_MAX }
};
static int g_pwm_fd = -1;

static int use_mock_hw(void) {
    const char *m = getenv("FH8632_HW_MOCK");
    if (m && !strcmp(m, "1")) return 1;
    return 0;
}

static int ensure_pwm_fd(void) {
    if (use_mock_hw()) return -1;
    if (g_pwm_fd >= 0) return g_pwm_fd;
    g_pwm_fd = open(FH_PWM_DEV_PATH, O_RDWR | O_CLOEXEC);
    return g_pwm_fd;
}

static void hw_pwm_stop(void) {
    int fd = ensure_pwm_fd();
    if (fd < 0) return;
    uint32_t mask = 0;
    (void)ioctl(fd, FH_IOCTL_ENABLE_MUL_PWM, &mask);
    for (int i = 0; i < 4; i++) {
        struct fh_pwm_chip_data_uapi d;
        memset(&d, 0, sizeof d);
        d.id = k_pwm_channels[i];
        d.config.stop = FH_PWM_STOPCTRL_ATONCE | FH_PWM_STOPLVL_LOW;
        (void)ioctl(fd, FH_IOCTL_DISABLE_PWM, &d);
    }
}

static int ptz_mux_gpio(void) {
    const char *e = getenv("FH8632_PTZ_MUX_GPIO");
    if (e && e[0]) {
        int g = atoi(e);
        if (g >= 0 && g <= 127) return g;
    }
    return FH8632_GPIO_PTZ_MUX;
}

/* Program Fullhan 4-phase quadrature stepper burst on PWM 1,2,4,5 (non-blocking) */
static void hw_pwm_start(int axis_idx, int64_t steps, unsigned period_us) {
    int fd = ensure_pwm_fd();
    if (fd < 0 || steps == 0) return;

    /* Select H/V axis mux GPIO (pan=0, tilt=1) before energizing coils */
    (void)fh8632_gpio_write(ptz_mux_gpio(), axis_idx == 0 ? 1 : 0);

    int forward = steps > 0;
    uint64_t abs_steps = (steps > 0) ? (uint64_t)steps : (uint64_t)(-steps);
    uint64_t cycles64 = (abs_steps + 3ULL) / 4ULL;
    if (cycles64 == 0) cycles64 = 1;
    if (cycles64 > 0x00FFFFFFULL) cycles64 = 0x00FFFFFFULL;
    unsigned int cycles = (unsigned int)cycles64;

    /* Full 4-step electrical cycle period = 4 * step_period_us */
    unsigned int period_ns = period_us * 4000u;
    unsigned int duty_ns   = (period_ns / 8u) * 3u; /* 37.5% half-step/quadrature overlap */
    unsigned int quarter   = period_ns / 4u;

    for (int i = 0; i < 4; i++) {
        struct fh_pwm_chip_data_uapi d;
        memset(&d, 0, sizeof d);
        d.id = k_pwm_channels[i];
        d.config.period_ns = period_ns;
        d.config.duty_ns   = duty_ns;
        d.config.pulses    = cycles;
        d.config.stop      = FH_PWM_STOPCTRL_AFTERFINISH | FH_PWM_STOPLVL_LOW;
        d.config.phase_ns  = forward ? ((unsigned int)i * quarter)
                                     : ((unsigned int)(3 - i) * quarter);
        (void)ioctl(fd, FH_IOCTL_SET_PWM_DUTY_CYCLE, &d);
    }

    uint32_t mask = FH_PWM_STEPPER_MASK;
    (void)ioctl(fd, FH_IOCTL_ENABLE_MUL_PWM, &mask);
}

static int hw_pwm_is_busy(void) {
    int fd = ensure_pwm_fd();
    if (fd < 0) return 0;
    struct fh_pwm_chip_data_uapi d;
    memset(&d, 0, sizeof d);
    d.id = k_pwm_channels[0];
    if (ioctl(fd, FH_IOCTL_GET_PWM_DUTY_CYCLE, &d) != 0) return 0;
    return d.status.busy ? 1 : 0;
}

static int64_t calc_duration_ms(uint64_t abs_steps, unsigned period_us) {
    const char *scale = getenv("FH8632_MOCK_SPEEDUP");
    int div = (scale && atoi(scale) > 1) ? atoi(scale) : 1;
    if (abs_steps > 10000000ULL) abs_steps = 10000000ULL;
    int64_t us = (int64_t)abs_steps * (int64_t)period_us;
    int64_t ms = (us + 999LL) / 1000LL;
    if (div > 1) ms /= div;
    return ms < 1 ? 1 : ms;
}

static long clamp_to_limits(const struct stepper_axis *a, long long target) {
    if (!a->has_limits) {
        if (target < STEP_UNLIM_MIN) return STEP_UNLIM_MIN;
        if (target > STEP_UNLIM_MAX) return STEP_UNLIM_MAX;
        return (long)target;
    }
    if (target < a->min_lim) return a->min_lim;
    if (target > a->max_lim) return a->max_lim;
    return (long)target;
}

static void start_axis_now(int idx, int64_t now) {
    struct stepper_axis *a = &g_axes[idx];
    long target = clamp_to_limits(a, (long long)a->pos + (long long)a->pending_steps);
    int64_t delta = (int64_t)target - (int64_t)a->pos;
    a->queued = 0;
    a->pending_steps = 0;
    if (delta == 0) {
        a->moving = 0;
        a->active_hw = 0;
        return;
    }
    uint64_t abs_delta = (delta > 0) ? (uint64_t)delta : (uint64_t)(-delta);
    a->start_pos  = a->pos;
    a->target_pos = target;
    a->start_ms   = now;
    a->end_ms     = now + calc_duration_ms(abs_delta, a->period_us);
    a->moving     = 1;
    a->active_hw  = 1;
    hw_pwm_start(idx, delta, a->period_us);
}

static void stepper_poll(int64_t now) {
    for (int i = 0; i < 2; i++) {
        struct stepper_axis *a = &g_axes[i];
        if (!a->active_hw) continue;

        int64_t dur = a->end_ms - a->start_ms;
        int64_t el  = now - a->start_ms;
        if (el < 0) el = 0;

        if (now >= a->end_ms) {
            /* If real hardware is still finishing last cycle, wait briefly up to +150ms */
            if (ensure_pwm_fd() >= 0 && hw_pwm_is_busy() && (now - a->end_ms) < 150) {
                a->pos = a->target_pos;
                continue;
            }
            hw_pwm_stop();
            a->pos       = a->target_pos;
            a->moving    = 0;
            a->active_hw = 0;
        } else if (dur > 0) {
            int64_t delta = (int64_t)a->target_pos - (int64_t)a->start_pos;
            int64_t cur = (int64_t)a->start_pos + (delta * el / dur);
            a->pos = clamp_to_limits(a, (long long)cur);
        }
    }

    /* Dispatch queued axis if hardware mux is now free */
    if (!g_axes[0].active_hw && !g_axes[1].active_hw) {
        for (int i = 0; i < 2; i++) {
            if (g_axes[i].queued) {
                start_axis_now(i, now);
                break;
            }
        }
    }
}

static int dev_to_axis(const char *dev) {
    if (!dev) return -1;
    if (strstr(dev, "stepper0") || !strcmp(dev, "tilt")) return 0;
    if (strstr(dev, "stepper1") || !strcmp(dev, "pan"))  return 1;
    return -1;
}

void fh8632_stepper_reset(void) {
    hw_pwm_stop();
    if (g_pwm_fd >= 0) { close(g_pwm_fd); g_pwm_fd = -1; }
    memset(g_axes, 0, sizeof g_axes);
    for (int i = 0; i < 2; i++) {
        g_axes[i].min_lim = STEP_UNLIM_MIN;
        g_axes[i].max_lim = STEP_UNLIM_MAX;
    }
}

size_t fh8632_stepper_read(const char *dev, char *buf, size_t sz) {
    int idx = dev_to_axis(dev);
    if (idx < 0 || !buf || sz < 16) return 0;

    stepper_poll(monotonic_ms());
    const struct stepper_axis *a = &g_axes[idx];
    int n = snprintf(buf, sz, "pos: %ld, status: %s, limits: [%ld, %ld]\n",
                     a->pos, a->moving ? "moving" : "idle", a->min_lim, a->max_lim);
    if (n < 0) return 0;
    return ((size_t)n >= sz) ? (sz - 1) : (size_t)n;
}

int fh8632_stepper_write(const char *dev, const char *cmd) {
    int idx = dev_to_axis(dev);
    if (idx < 0 || !cmd) return 0;
    while (*cmd && isspace((unsigned char)*cmd)) cmd++;
    if (!*cmd) return 0;

    int64_t now = monotonic_ms();
    stepper_poll(now);

    struct stepper_axis *a = &g_axes[idx];
    int other = 1 - idx;

    switch (cmd[0]) {
    case '0':
    case '2': {
        long steps = 0;
        unsigned period_us = 1500;
        int parsed = sscanf(cmd + 1, " %ld , %u", &steps, &period_us);
        if (parsed < 1) return 0;
        if (period_us < STEP_US_MIN) period_us = STEP_US_MIN;
        if (period_us > STEP_US_MAX) period_us = STEP_US_MAX;

        /* Cancel any previous motion on THIS axis */
        if (a->active_hw) {
            hw_pwm_stop();
            a->active_hw = 0;
        }
        a->queued = 0;
        a->moving = 0;

        long target = clamp_to_limits(a, (long long)a->pos + (long long)steps);
        int64_t delta64 = (int64_t)target - (int64_t)a->pos;
        if (delta64 == 0) {
            if (g_axes[other].queued && !g_axes[other].active_hw)
                start_axis_now(other, now);
            return 1;
        }
        if (delta64 > STEP_UNLIM_MAX) delta64 = STEP_UNLIM_MAX;
        if (delta64 < -STEP_UNLIM_MAX) delta64 = -STEP_UNLIM_MAX;

        a->period_us     = period_us;
        a->pending_steps = (long)delta64;

        if (g_axes[other].active_hw) {
            /* Hardware PWM/mux busy with the other axis: queue non-blocking */
            a->moving = 1;
            a->queued = 1;
        } else {
            start_axis_now(idx, now);
        }
        return 1;
    }
    case '3': /* Stop */
        if (a->active_hw) {
            hw_pwm_stop();
            a->active_hw = 0;
        }
        a->queued = 0;
        a->moving = 0;
        a->pending_steps = 0;
        /* If the other axis was queued behind us, dispatch it right away */
        if (g_axes[other].queued && !g_axes[other].active_hw)
            start_axis_now(other, now);
        return 1;

    case '4': /* Zero current position */
        if (a->active_hw) {
            hw_pwm_stop();
            a->active_hw = 0;
        }
        a->queued = 0;
        a->moving = 0;
        a->pending_steps = 0;
        a->pos = 0;
        if (g_axes[other].queued && !g_axes[other].active_hw)
            start_axis_now(other, now);
        return 1;

    case '5': { /* Set symmetrical span limits: "5 0" clears, "5 T" sets [-T/2, T/2] */
        long span = 0;
        if (sscanf(cmd + 1, " %ld", &span) != 1) return 0;
        if (span <= 0) {
            a->has_limits = 0;
            a->min_lim = STEP_UNLIM_MIN;
            a->max_lim = STEP_UNLIM_MAX;
        } else {
            if (span > 1000000L) span = 1000000L;
            a->has_limits = 1;
            a->min_lim = -(span / 2);
            a->max_lim =  (span / 2);
        }
        return 1;
    }
    default:
        return 0;
    }
}

/* ================================================================ Majestic JPEG Snapshot */

static int poll_wait_fd(int fd, short events, int64_t deadline) {
    int64_t rem = deadline - monotonic_ms();
    if (rem <= 0) return 0;
    struct pollfd pfd = { .fd = fd, .events = events, .revents = 0 };
    for (;;) {
        int r = poll(&pfd, 1, (int)(rem > 30000 ? 30000 : rem));
        if (r < 0 && errno == EINTR) {
            rem = deadline - monotonic_ms();
            if (rem <= 0) return 0;
            continue;
        }
        return r;
    }
}

int fh8632_fetch_majestic_jpeg(uint8_t *buf, size_t max_sz, size_t *out_len, int timeout_ms) {
    if (!buf || max_sz < 64 || !out_len) return -1;
    *out_len = 0;
    if (timeout_ms <= 0 || timeout_ms > 5000) timeout_ms = 1200;

    const char *host = getenv("FH8632_SNAP_HOST");
    if (!host || !host[0]) host = "127.0.0.1";
    const char *port_s = getenv("FH8632_SNAP_PORT");
    int port = (port_s && port_s[0]) ? atoi(port_s) : 8080;
    if (port <= 0 || port > 65535) port = 8080;
    const char *path = getenv("FH8632_SNAP_PATH");
    if (!path || path[0] != '/') {
        path = "/image.jpg";
    } else {
        for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
            if (*p <= 0x20u || *p >= 0x7fu) return -1;
        }
    }

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port   = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &sa.sin_addr) != 1) return -1;

    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;

    int64_t deadline = monotonic_ms() + timeout_ms;
    int cr = connect(fd, (struct sockaddr *)&sa, sizeof sa);
    if (cr < 0) {
        if (errno != EINPROGRESS) { close(fd); return -1; }
        if (poll_wait_fd(fd, POLLOUT, deadline) <= 0) { close(fd); return -1; }
        int so_err = 0;
        socklen_t sl = sizeof so_err;
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &sl) != 0 || so_err != 0) {
            close(fd);
            return -1;
        }
    }

    char req[256];
    int req_n = snprintf(req, sizeof req,
                         "GET %s HTTP/1.0\r\nHost: %s:%d\r\nConnection: close\r\n\r\n",
                         path, host, port);
    if (req_n <= 0 || (size_t)req_n >= sizeof req) { close(fd); return -1; }

    size_t sent = 0;
    while (sent < (size_t)req_n) {
        if (poll_wait_fd(fd, POLLOUT, deadline) <= 0) { close(fd); return -1; }
        ssize_t w = send(fd, req + sent, (size_t)req_n - sent, MSG_NOSIGNAL);
        if (w <= 0) {
            if (w < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            close(fd);
            return -1;
        }
        sent += (size_t)w;
    }

    /* Read headers (up to 4 KiB) + body into caller's buf */
    char hdr[4096];
    size_t hdr_n = 0;
    size_t body_n = 0;
    int hdr_done = 0;

    for (;;) {
        if (poll_wait_fd(fd, POLLIN, deadline) <= 0) {
            close(fd);
            return -1;
        }
        if (!hdr_done) {
            if (hdr_n >= sizeof hdr - 1) { close(fd); return -1; }
            ssize_t r = recv(fd, hdr + hdr_n, sizeof hdr - 1 - hdr_n, 0);
            if (r < 0) {
                if (errno == EINTR || errno == EAGAIN) continue;
                close(fd);
                return -1;
            }
            if (r == 0) { close(fd); return -1; }
            hdr_n += (size_t)r;
            hdr[hdr_n] = 0;

            char *sep = strstr(hdr, "\r\n\r\n");
            if (!sep) continue;

            /* Validate HTTP/1.x 200 status strictly within the first status line */
            if (strncmp(hdr, "HTTP/1.", 7) != 0) { close(fd); return -1; }
            const char *eol = strstr(hdr, "\r\n");
            if (!eol) { close(fd); return -1; }
            const char *sp = memchr(hdr, ' ', (size_t)(eol - hdr));
            if (!sp || atoi(sp + 1) != 200) { close(fd); return -1; }

            hdr_done = 1;
            size_t body_off = (size_t)((sep + 4) - hdr);
            size_t rem_in_hdr = hdr_n - body_off;
            if (rem_in_hdr > max_sz) { close(fd); return -1; }
            if (rem_in_hdr > 0) {
                memcpy(buf, hdr + body_off, rem_in_hdr);
                body_n = rem_in_hdr;
            }
        } else {
            /* Allow reading 1 extra byte to detect oversized payloads cleanly */
            uint8_t extra[1];
            ssize_t r;
            if (body_n < max_sz) {
                r = recv(fd, buf + body_n, max_sz - body_n, 0);
            } else {
                r = recv(fd, extra, sizeof extra, 0);
                if (r > 0) { close(fd); return -1; } /* Exceeds max_sz */
            }
            if (r < 0) {
                if (errno == EINTR || errno == EAGAIN) continue;
                close(fd);
                return -1;
            }
            if (r == 0) break;
            body_n += (size_t)r;
        }
    }
    close(fd);

    /* Validate JPEG SOI (0xFF 0xD8) and EOI (0xFF 0xD9 within trailing 16 bytes) */
    if (body_n < 4 || buf[0] != 0xFF || buf[1] != 0xD8) return -1;
    int has_eoi = 0;
    size_t tail_start = (body_n > 16) ? (body_n - 16) : 2;
    for (size_t i = tail_start; i + 1 < body_n; i++) {
        if (buf[i] == 0xFF && buf[i + 1] == 0xD9) { has_eoi = 1; break; }
    }
    if (!has_eoi) return -1;
    *out_len = body_n;
    return 0;
}
