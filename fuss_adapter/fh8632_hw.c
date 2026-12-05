/* SPDX-License-Identifier: MIT */
/*
 * fh8632_hw.c - Fullhan FH8632V2 (OpenIPC fh8833v100) dual-motor PTZ, GPIO, and snapshot backend
 *
 * Verified real-silicon Xiaoyi FH8632V2 (hw_ver[8]=='1') motor hardware:
 *   - Pan  (/dev/stepper1, idx 1, 3680 half-steps): Fullhan hardware PWM (/dev/fh_pwm)
 *     channels PWM1 (PAD22), PWM2 (PAD23), PWM4 (PAD28), PWM5 (PAD29), mask 0x36.
 *     8 half-steps per electrical cycle (YI_STEPS_PER_T=8), period_ns >= 10,000,000 ns
 *     (1250 us/half-step), 37.5% duty (3/8 period), quarter-period quadrature phases.
 *   - Tilt (/dev/stepper0, idx 0, 1040 half-steps): 4-GPIO 8-phase half-step wave on
 *     GPIO46 (PAD32), GPIO41 (PAD26), GPIO34 (PAD17), GPIO17 (PAD18) with phase sequence
 *     {0x9, 0x1, 0x3, 0x2, 0x6, 0x4, 0xc, 0x8} (bit3=46..bit0=17), >= 1150 us/half-step,
 *     coils de-energized to (0,0,0,0) immediately on stop or completion.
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
#include <pthread.h>
#include <sched.h>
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

/* Pan motor: 4-phase quadrature channels verified from FH8632V2 dmesg + pwmv2-fullhan.ko */
static const int k_pan_pwm_channels[4] = { 1, 2, 4, 5 };
#define FH_PWM_PAN_MASK              ((1u << 1) | (1u << 2) | (1u << 4) | (1u << 5))
#define FH_PWM_STEPS_PER_CYCLE       8ULL /* YI_STEPS_PER_T = 8 half-steps per PWM pulse */

/* Tilt motor: 4-coil GPIOs and 8-phase half-step sequence verified from gpio_wave.ko + dispatch */
static const int k_tilt_gpios[4] = {
    FH8632_GPIO_TILT_A, FH8632_GPIO_TILT_B, FH8632_GPIO_TILT_C, FH8632_GPIO_TILT_D
};
static const uint8_t k_tilt_phases[8] = {
    0x9u, 0x1u, 0x3u, 0x2u, 0x6u, 0x4u, 0xcu, 0x8u
};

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

static int64_t monotonic_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static int64_t monotonic_ms(void) {
    return monotonic_ns() / 1000000LL;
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

/* ================================================================ Dual-Motor PTZ */

#define STEP_UNLIM_MIN       (-2147483647L - 1L)
#define STEP_UNLIM_MAX       ( 2147483647L)
#define STEP_US_MIN          500u
#define STEP_US_MAX          20000u

/* Hardware stall-prevention floors verified from stock hw_ver + pwmv2-fullhan.ko + dispatch */
#define PAN_HW_STEP_US_MIN       FH8632_PAN_CAL_US       /* 8 * 1250 us = 10,000,000 ns (10 ms stock cycle) */
#define PAN_HW_STEP_US_MAX       4000u                   /* 8 * 4000 us = 32,000,000 ns (fits 24-bit PWM CFG0) */
#define TILT_HW_STEP_US_UP_MIN   FH8632_TILT_UP_US_MIN   /* stock hw[57:60]*10 + 30 = 1180 us UP (vs gravity) */
#define TILT_HW_STEP_US_DOWN_MIN FH8632_TILT_DOWN_US_MIN /* stock hw[57:60]*10 = 1150 us DOWN */
#define TILT_HW_STEP_US_MAX      20000u

struct stepper_axis {
    long pos;
    long min_lim;
    long max_lim;
    int  has_limits;

    int  moving;       /* 1 if currently stepping */
    int  active_hw;    /* 1 if driven by active PWM burst or Tilt worker */

    long start_pos;
    long target_pos;
    unsigned period_us;
    int64_t start_ms;
    int64_t end_ms;
};

/* index 0 = tilt (/dev/stepper0, 4-GPIO 8-phase), index 1 = pan (/dev/stepper1, PWM1/2/4/5) */
static struct stepper_axis g_axes[2] = {
    { .min_lim = STEP_UNLIM_MIN, .max_lim = STEP_UNLIM_MAX },
    { .min_lim = STEP_UNLIM_MIN, .max_lim = STEP_UNLIM_MAX }
};
static int g_pwm_fd = -1;

/* Tilt GPIO stepper worker state (only runs during active Tilt motion) */
struct tilt_job {
    uint64_t steps;
    int      dir;      /* +1 (UP) or -1 (DOWN) */
    unsigned step_us;
};

static pthread_mutex_t g_tilt_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_t       g_tilt_thread;
static int             g_tilt_thread_valid = 0;
static int             g_tilt_atexit_reg   = 0;
static int             g_tilt_cancel       = 0;
static int             g_tilt_done         = 1;
static unsigned int    g_tilt_phase        = 0;
static struct tilt_job g_tilt_job;

static int use_mock_hw(void) {
    const char *m = getenv("FH8632_HW_MOCK");
    if (m && !strcmp(m, "1")) return 1;
    return 0;
}

static int tilt_use_gpio_worker(void) {
    if (!use_mock_hw()) return 1;
    const char *live = getenv("FH8632_TILT_GPIO_LIVE");
    return (live && !strcmp(live, "1")) ? 1 : 0;
}

static int mock_speedup_div(void) {
    const char *scale = getenv("FH8632_MOCK_SPEEDUP");
    if (!scale || !scale[0]) return 1;
    int div = atoi(scale);
    return (div > 1) ? div : 1;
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

static int64_t calc_duration_ms(uint64_t abs_steps, unsigned period_us) {
    int div = mock_speedup_div();
    if (abs_steps > 10000000ULL) abs_steps = 10000000ULL;
    int64_t us = (int64_t)abs_steps * (int64_t)period_us;
    int64_t ms = (us + 999LL) / 1000LL;
    if (div > 1) ms /= div;
    return ms < 1 ? 1 : ms;
}

/* ---------------- Pan hardware backend: Fullhan /dev/fh_pwm (PWM1, 2, 4, 5) ---------------- */

static int ensure_pwm_fd(void) {
    if (use_mock_hw()) return -1;
    if (g_pwm_fd >= 0) return g_pwm_fd;
    g_pwm_fd = open(FH_PWM_DEV_PATH, O_RDWR | O_CLOEXEC);
    return g_pwm_fd;
}

static void hw_pan_pwm_stop(void) {
    int fd = ensure_pwm_fd();
    if (fd < 0) return;
    uint32_t mask = 0;
    (void)ioctl(fd, FH_IOCTL_ENABLE_MUL_PWM, &mask);
    for (int i = 0; i < 4; i++) {
        struct fh_pwm_chip_data_uapi d;
        memset(&d, 0, sizeof d);
        d.id = k_pan_pwm_channels[i];
        d.config.stop = FH_PWM_STOPCTRL_ATONCE | FH_PWM_STOPLVL_LOW;
        (void)ioctl(fd, FH_IOCTL_DISABLE_PWM, &d);
    }
}

/*
 * Program Fullhan 4-phase quadrature stepper burst on PWM 1, 2, 4, 5 (Pan / Horizontal).
 * Returns actual hardware burst duration in ms (>0) if programmed, or 0 in mock/no-device mode.
 */
static int64_t hw_pan_pwm_start(int64_t steps, unsigned period_us) {
    int fd = ensure_pwm_fd();
    if (fd < 0 || steps == 0) return 0;

    /* Always clear GLOBAL_CTRL2 first so ENABLE_MUL_PWM(0x36) creates a clean 0->1 trigger */
    hw_pan_pwm_stop();

    unsigned eff_us = period_us;
    if (eff_us < PAN_HW_STEP_US_MIN) eff_us = PAN_HW_STEP_US_MIN;
    if (eff_us > PAN_HW_STEP_US_MAX) eff_us = PAN_HW_STEP_US_MAX;

    int forward = steps > 0;
    uint64_t abs_steps = forward ? (uint64_t)steps : (uint64_t)(-steps);
    uint64_t cycles64 = (abs_steps + (FH_PWM_STEPS_PER_CYCLE - 1ULL)) / FH_PWM_STEPS_PER_CYCLE;
    if (cycles64 == 0) cycles64 = 1;
    if (cycles64 > 0x00FFFFFFULL) cycles64 = 0x00FFFFFFULL;
    unsigned int cycles = (unsigned int)cycles64;

    /* 1 electrical PWM cycle = 8 half-steps (exact stock YI_STEPS_PER_T=8, 10 ms @ 1250 us) */
    unsigned int period_ns = eff_us * 8000u;
    unsigned int duty_ns   = (period_ns / 8u) * 3u; /* 37.5% half-step quadrature overlap */
    unsigned int quarter   = period_ns / 4u;

    /* Match stock dmesg phase order: RIGHT (+steps, dir 3) = PWM1:3/4, PWM2:2/4, PWM4:1/4, PWM5:0 */
    for (int i = 0; i < 4; i++) {
        struct fh_pwm_chip_data_uapi d;
        memset(&d, 0, sizeof d);
        d.id = k_pan_pwm_channels[i];
        d.config.period_ns = period_ns;
        d.config.duty_ns   = duty_ns;
        d.config.pulses    = cycles;
        d.config.stop      = FH_PWM_STOPCTRL_AFTERFINISH | FH_PWM_STOPLVL_LOW;
        d.config.phase_ns  = forward ? ((unsigned int)(3 - i) * quarter)
                                     : ((unsigned int)i * quarter);
        (void)ioctl(fd, FH_IOCTL_SET_PWM_DUTY_CYCLE, &d);
    }

    uint32_t mask = FH_PWM_PAN_MASK;
    (void)ioctl(fd, FH_IOCTL_ENABLE_MUL_PWM, &mask);

    int64_t dur_ms = (int64_t)((cycles64 * (uint64_t)period_ns + 999999ULL) / 1000000ULL);
    return dur_ms < 1 ? 1 : dur_ms;
}

static int hw_pan_pwm_is_busy(void) {
    int fd = ensure_pwm_fd();
    if (fd < 0) return 0;
    struct fh_pwm_chip_data_uapi d;
    memset(&d, 0, sizeof d);
    d.id = k_pan_pwm_channels[0];
    if (ioctl(fd, FH_IOCTL_GET_PWM_DUTY_CYCLE, &d) != 0) return 0;
    return d.status.busy ? 1 : 0;
}

/* ---------------- Tilt hardware backend: 4-GPIO 8-phase wave (GPIO46/41/34/17) ---------------- */

static void write_gpio_bit(int fd, char bit) {
    ssize_t r;
    do {
        r = pwrite(fd, &bit, 1, 0);
    } while (r < 0 && errno == EINTR);
    (void)r;
}

static int open_tilt_gpio_fds(int fds[4]) {
    for (int i = 0; i < 4; i++) fds[i] = -1;
    for (int i = 0; i < 4; i++) {
        char dir[192], path[224];
        if (resolve_gpio_dir(k_tilt_gpios[i], dir, sizeof dir) != 0) goto fail;
        int n = snprintf(path, sizeof path, "%s/direction", dir);
        if (n < 0 || (size_t)n >= sizeof path) goto fail;
        if (write_text_file(path, "low") != 0) {
            if (write_text_file(path, "out") != 0) goto fail;
        }
        n = snprintf(path, sizeof path, "%s/value", dir);
        if (n < 0 || (size_t)n >= sizeof path) goto fail;
        fds[i] = open(path, O_WRONLY | O_CLOEXEC);
        if (fds[i] < 0) goto fail;
        write_gpio_bit(fds[i], '0');
    }
    return 0;
fail:
    for (int i = 0; i < 4; i++) {
        if (fds[i] >= 0) {
            write_gpio_bit(fds[i], '0');
            close(fds[i]);
            fds[i] = -1;
        }
    }
    return -1;
}

static void write_tilt_pattern(const int fds[4], uint8_t pat) {
    for (int i = 0; i < 4; i++) {
        if (fds[i] < 0) continue;
        const char bit = ((pat >> (3 - i)) & 1u) ? '1' : '0';
        write_gpio_bit(fds[i], bit);
    }
}

static void close_tilt_gpio_fds(int fds[4]) {
    for (int i = 0; i < 4; i++) {
        if (fds[i] >= 0) {
            write_gpio_bit(fds[i], '0');
            close(fds[i]);
            fds[i] = -1;
        }
    }
}

/*
 * Adaptive sub-millisecond step pacer:
 * - On kernels with CONFIG_HIGH_RES_TIMERS (res <= 100 us): uses clock_nanosleep(TIMER_ABSTIME).
 * - On FH8632V2 Linux 3.0.8 (CONFIG_HZ=100, !CONFIG_HIGH_RES_TIMERS, 1 MHz clocksource_fh):
 *   sleeps coarse chunks (>15 ms) via nanosleep and paces the remaining sub-jiffy window with
 *   sched_yield() + CLOCK_MONOTONIC so 1.15 ms half-steps stay accurate without starving majestic.
 */
static void tilt_wait_until(int64_t target_ns, int high_res) {
    if (high_res) {
        for (;;) {
            if (__atomic_load_n(&g_tilt_cancel, __ATOMIC_ACQUIRE)) return;
            int64_t now = monotonic_ns();
            int64_t rem = target_ns - now;
            if (rem <= 0) return;
            int64_t wake = (rem > 5000000LL) ? (now + 5000000LL) : target_ns;
            struct timespec ts;
            ts.tv_sec  = (time_t)(wake / 1000000000LL);
            ts.tv_nsec = (long)(wake % 1000000000LL);
            (void)clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
        }
    }

    for (;;) {
        if (__atomic_load_n(&g_tilt_cancel, __ATOMIC_ACQUIRE)) return;
        int64_t rem = target_ns - monotonic_ns();
        if (rem <= 0) return;
        if (rem > 15000000LL) {
            int64_t sleep_ns = rem - 12000000LL;
            if (sleep_ns > 10000000LL) sleep_ns = 10000000LL;
            struct timespec req = { 0, (long)sleep_ns };
            (void)nanosleep(&req, NULL);
        } else {
            sched_yield();
        }
    }
}

static void *tilt_worker_fn(void *arg) {
    (void)arg;
    struct tilt_job job = g_tilt_job;
    int fds[4];
    int have_gpio = (open_tilt_gpio_fds(fds) == 0);

    struct timespec res = { 0, 10000000L };
    (void)clock_getres(CLOCK_MONOTONIC, &res);
    int high_res = (res.tv_sec == 0 && res.tv_nsec <= 100000L);

    int64_t step_ns = (int64_t)job.step_us * 1000LL;
    int64_t next_ns = monotonic_ns();
    unsigned int phase = g_tilt_phase & 7u;

    for (uint64_t s = 0; s < job.steps; s++) {
        if (__atomic_load_n(&g_tilt_cancel, __ATOMIC_ACQUIRE)) break;

        uint8_t pat;
        if (job.dir > 0) {
            pat = k_tilt_phases[phase];
            phase = (phase + 1u) & 7u;
        } else {
            phase = (phase + 7u) & 7u;
            pat = k_tilt_phases[phase];
        }

        if (have_gpio) write_tilt_pattern(fds, pat);

        pthread_mutex_lock(&g_tilt_mu);
        g_axes[0].pos = clamp_to_limits(&g_axes[0], (long long)g_axes[0].pos + (long long)job.dir);
        pthread_mutex_unlock(&g_tilt_mu);

        next_ns += step_ns;
        int64_t now = monotonic_ns();
        if (now > next_ns + 20000000LL) next_ns = now; /* prevent post-preemption burst stall */
        tilt_wait_until(next_ns, high_res);
    }

    /* Always de-energize all 4 Tilt coils (0,0,0,0) on stop or completion */
    if (have_gpio) close_tilt_gpio_fds(fds);

    pthread_mutex_lock(&g_tilt_mu);
    g_tilt_phase       = phase;
    g_axes[0].moving    = 0;
    g_axes[0].active_hw = 0;
    pthread_mutex_unlock(&g_tilt_mu);

    __atomic_store_n(&g_tilt_done, 1, __ATOMIC_RELEASE);
    return NULL;
}

static void tilt_reap_if_finished(void) {
    if (g_tilt_thread_valid && __atomic_load_n(&g_tilt_done, __ATOMIC_ACQUIRE)) {
        (void)pthread_join(g_tilt_thread, NULL);
        g_tilt_thread_valid = 0;
    }
}

static void tilt_stop_worker(void) {
    if (g_tilt_thread_valid) {
        __atomic_store_n(&g_tilt_cancel, 1, __ATOMIC_RELEASE);
        (void)pthread_join(g_tilt_thread, NULL);
        g_tilt_thread_valid = 0;
    }
    pthread_mutex_lock(&g_tilt_mu);
    g_axes[0].moving    = 0;
    g_axes[0].active_hw = 0;
    pthread_mutex_unlock(&g_tilt_mu);
}

static void tilt_atexit_cleanup(void) {
    tilt_stop_worker();
    hw_pan_pwm_stop();
}

static int tilt_start_worker(int64_t delta, unsigned period_us) {
    tilt_stop_worker();
    if (delta == 0) return 0;

    unsigned eff_us = period_us;
    if (!use_mock_hw()) {
        unsigned min_us = (delta > 0) ? TILT_HW_STEP_US_UP_MIN : TILT_HW_STEP_US_DOWN_MIN;
        if (eff_us < min_us) eff_us = min_us;
        if (eff_us > TILT_HW_STEP_US_MAX) eff_us = TILT_HW_STEP_US_MAX;
    } else {
        int div = mock_speedup_div();
        if (div > 1) {
            eff_us /= (unsigned)div;
            if (eff_us < 50u) eff_us = 50u;
        }
    }

    uint64_t abs_delta = (delta > 0) ? (uint64_t)delta : (uint64_t)(-delta);
    g_tilt_job.steps   = abs_delta;
    g_tilt_job.dir     = (delta > 0) ? 1 : -1;
    g_tilt_job.step_us = eff_us;

    __atomic_store_n(&g_tilt_cancel, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_tilt_done, 0, __ATOMIC_RELEASE);

    pthread_mutex_lock(&g_tilt_mu);
    g_axes[0].moving    = 1;
    g_axes[0].active_hw = 1;
    pthread_mutex_unlock(&g_tilt_mu);

    if (!g_tilt_atexit_reg) {
        atexit(tilt_atexit_cleanup);
        g_tilt_atexit_reg = 1;
    }

    if (pthread_create(&g_tilt_thread, NULL, tilt_worker_fn, NULL) != 0) {
        pthread_mutex_lock(&g_tilt_mu);
        g_axes[0].moving    = 0;
        g_axes[0].active_hw = 0;
        pthread_mutex_unlock(&g_tilt_mu);
        __atomic_store_n(&g_tilt_done, 1, __ATOMIC_RELEASE);
        return -1;
    }
    g_tilt_thread_valid = 1;
    return 0;
}

/* ---------------- Common Stepper State Machine (Independent Axes) ---------------- */

static void start_axis_now(int idx, int64_t delta, unsigned period_us, int64_t now) {
    struct stepper_axis *a = &g_axes[idx];
    if (delta == 0) {
        if (idx == 0) {
            pthread_mutex_lock(&g_tilt_mu);
            a->moving = 0;
            a->active_hw = 0;
            pthread_mutex_unlock(&g_tilt_mu);
        } else {
            a->moving = 0;
            a->active_hw = 0;
        }
        return;
    }

    uint64_t abs_delta = (delta > 0) ? (uint64_t)delta : (uint64_t)(-delta);
    long target = clamp_to_limits(a, (long long)a->pos + (long long)delta);

    if (idx == 0) {
        /* Tilt (/dev/stepper0): dedicated 4-GPIO 8-phase wave worker */
        a->start_pos  = a->pos;
        a->target_pos = target;
        a->period_us  = period_us;
        a->start_ms   = now;
        if (tilt_use_gpio_worker() && tilt_start_worker(delta, period_us) == 0) {
            a->end_ms = now + calc_duration_ms(abs_delta, period_us);
            return;
        }
        /* Mock time-based fallback (e.g., FH8632_HW_MOCK=1 without live GPIO sysfs) */
        a->end_ms    = now + calc_duration_ms(abs_delta, period_us);
        a->moving    = 1;
        a->active_hw = 1;
        return;
    }

    /* Pan (/dev/stepper1): Fullhan hardware PWM1/2/4/5 */
    a->start_pos  = a->pos;
    a->target_pos = target;
    a->period_us  = period_us;
    a->start_ms   = now;
    int64_t hw_dur_ms = hw_pan_pwm_start(delta, period_us);
    a->end_ms     = now + ((hw_dur_ms > 0) ? hw_dur_ms : calc_duration_ms(abs_delta, period_us));
    a->moving     = 1;
    a->active_hw  = 1;
}

static void stepper_poll(int64_t now) {
    /* 1. Tilt (idx 0): reap worker if finished, or update mock progress */
    tilt_reap_if_finished();
    if (!g_tilt_thread_valid && !tilt_use_gpio_worker()) {
        struct stepper_axis *t = &g_axes[0];
        if (t->active_hw) {
            int64_t dur = t->end_ms - t->start_ms;
            int64_t el  = now - t->start_ms;
            if (el < 0) el = 0;
            if (now >= t->end_ms) {
                t->pos       = t->target_pos;
                t->moving    = 0;
                t->active_hw = 0;
            } else if (dur > 0) {
                int64_t delta = (int64_t)t->target_pos - (int64_t)t->start_pos;
                int64_t cur = (int64_t)t->start_pos + (delta * el / dur);
                t->pos = clamp_to_limits(t, (long long)cur);
            }
        }
    }

    /* 2. Pan (idx 1): update hardware PWM progress / completion */
    struct stepper_axis *p = &g_axes[1];
    if (p->active_hw) {
        int64_t dur = p->end_ms - p->start_ms;
        int64_t el  = now - p->start_ms;
        if (el < 0) el = 0;

        if (now >= p->end_ms) {
            /* If real hardware PWM is still finishing last pulse, wait briefly up to +150ms */
            if (ensure_pwm_fd() >= 0 && hw_pan_pwm_is_busy() && (now - p->end_ms) < 150) {
                p->pos = p->target_pos;
                return;
            }
            hw_pan_pwm_stop();
            p->pos       = p->target_pos;
            p->moving    = 0;
            p->active_hw = 0;
        } else if (dur > 0) {
            int64_t delta = (int64_t)p->target_pos - (int64_t)p->start_pos;
            int64_t cur = (int64_t)p->start_pos + (delta * el / dur);
            p->pos = clamp_to_limits(p, (long long)cur);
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
    tilt_stop_worker();
    hw_pan_pwm_stop();
    if (g_pwm_fd >= 0) { close(g_pwm_fd); g_pwm_fd = -1; }
    pthread_mutex_lock(&g_tilt_mu);
    memset(g_axes, 0, sizeof g_axes);
    for (int i = 0; i < 2; i++) {
        g_axes[i].min_lim = STEP_UNLIM_MIN;
        g_axes[i].max_lim = STEP_UNLIM_MAX;
    }
    g_tilt_phase = 0;
    pthread_mutex_unlock(&g_tilt_mu);
}

size_t fh8632_stepper_read(const char *dev, char *buf, size_t sz) {
    int idx = dev_to_axis(dev);
    if (idx < 0 || !buf || sz < 16) return 0;

    stepper_poll(monotonic_ms());

    long pos, min_lim, max_lim;
    int moving;
    if (idx == 0) {
        pthread_mutex_lock(&g_tilt_mu);
        pos     = g_axes[0].pos;
        moving  = g_axes[0].moving;
        min_lim = g_axes[0].min_lim;
        max_lim = g_axes[0].max_lim;
        pthread_mutex_unlock(&g_tilt_mu);
    } else {
        pos     = g_axes[1].pos;
        moving  = g_axes[1].moving;
        min_lim = g_axes[1].min_lim;
        max_lim = g_axes[1].max_lim;
    }

    int n = snprintf(buf, sz, "pos: %ld, status: %s, limits: [%ld, %ld]\n",
                     pos, moving ? "moving" : "idle", min_lim, max_lim);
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

    switch (cmd[0]) {
    case '0':
    case '2': {
        long steps = 0;
        unsigned period_us = 1500;
        int parsed = sscanf(cmd + 1, " %ld , %u", &steps, &period_us);
        if (parsed < 1) return 0;
        if (period_us < STEP_US_MIN) period_us = STEP_US_MIN;
        if (period_us > STEP_US_MAX) period_us = STEP_US_MAX;

        /* Cancel any previous motion on THIS axis only (other axis stays independent) */
        if (idx == 0) {
            tilt_stop_worker();
        } else if (a->active_hw) {
            hw_pan_pwm_stop();
            a->active_hw = 0;
            a->moving = 0;
        }

        long target = clamp_to_limits(a, (long long)a->pos + (long long)steps);
        int64_t delta64 = (int64_t)target - (int64_t)a->pos;
        if (delta64 == 0) return 1;
        if (delta64 > STEP_UNLIM_MAX) delta64 = STEP_UNLIM_MAX;
        if (delta64 < -STEP_UNLIM_MAX) delta64 = -STEP_UNLIM_MAX;

        start_axis_now(idx, delta64, period_us, now);
        return 1;
    }
    case '3': /* Stop */
        if (idx == 0) {
            tilt_stop_worker();
        } else {
            if (a->active_hw) hw_pan_pwm_stop();
            a->active_hw = 0;
            a->moving = 0;
        }
        return 1;

    case '4': /* Zero current position */
        if (idx == 0) {
            tilt_stop_worker();
            pthread_mutex_lock(&g_tilt_mu);
            a->pos = 0;
            pthread_mutex_unlock(&g_tilt_mu);
        } else {
            if (a->active_hw) hw_pan_pwm_stop();
            a->active_hw = 0;
            a->moving = 0;
            a->pos = 0;
        }
        return 1;

    case '5': { /* Set symmetrical span limits: "5 0" clears, "5 T" sets [-T/2, T/2] */
        long span = 0;
        if (sscanf(cmd + 1, " %ld", &span) != 1) return 0;
        if (idx == 0) pthread_mutex_lock(&g_tilt_mu);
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
        if (idx == 0) pthread_mutex_unlock(&g_tilt_mu);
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
