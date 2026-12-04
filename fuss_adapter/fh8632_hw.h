/* SPDX-License-Identifier: MIT */
/*
 * fh8632_hw.h - Clean-room hardware adapter for Fullhan FH8632V2 (OpenIPC fh8833v100)
 *
 * Provides:
 *   1. Non-blocking pan/tilt stepper control via Fullhan /dev/fh_pwm (PWM1,2,4,5)
 *      and GPIO61 H/V axis mux, exposing the same text protocol as /dev/stepper0|1
 *      for Fuss-Cam's onvifd.
 *   2. Sysfs GPIO helper supporting both Fullhan's uppercase /sys/class/gpio/GPIO<N>
 *      and standard Linux /sys/class/gpio/gpio<N>.
 *   3. Bounded, non-blocking HTTP JPEG snapshot fetcher against local OpenIPC
 *      majestic (http://127.0.0.1:8080/image.jpg).
 */
#ifndef FH8632_HW_H
#define FH8632_HW_H

#include <stddef.h>
#include <stdint.h>

/* Verified FH8632V2 Xiaoyi board GPIOs (from factory hw_info + boot dmesg) */
#define FH8632_GPIO_ALARM_LED   3
#define FH8632_GPIO_SENSOR_RST  13
#define FH8632_GPIO_BUTTON      16
#define FH8632_GPIO_WHITE_LED   22
#define FH8632_GPIO_IR_LED      24
#define FH8632_GPIO_IRCUT_A     42
#define FH8632_GPIO_IRCUT_B     43
#define FH8632_GPIO_PTZ_MUX     61

/* Factory PTZ travel spans from hw_info (hw23_26_x_step=3680, hw27_30_y_step=1040) */
#define FH8632_PAN_TOTAL_STEPS  3680L
#define FH8632_TILT_TOTAL_STEPS 1040L

/* Maximum JPEG snapshot size accepted from majestic (matches onvifd SNAP_MAX) */
#define FH8632_SNAP_MAX_BYTES   (1024u << 10)

/* Sysfs GPIO helpers (0 on success, -1 on error). */
int fh8632_gpio_write(int gpio, int val);
int fh8632_gpio_read(int gpio, int *val_out);
int fh8632_ircut_set(int night_mode);

/*
 * Stepper driver shim matching onvifd's /dev/stepper1 (pan) and /dev/stepper0 (tilt).
 *   fh8632_stepper_read:  writes "pos: %ld, status: %s, limits: [%ld, %ld]\n" into buf.
 *                         Returns bytes written (>0) on success, 0 on error.
 *   fh8632_stepper_write: parses commands "0 steps,us", "2 steps,us", "3", "4", "5 span".
 *                         Returns 1 on success, 0 on invalid/error.
 *   fh8632_stepper_reset: resets internal state (for unit tests).
 */
size_t fh8632_stepper_read(const char *dev, char *buf, size_t sz);
int    fh8632_stepper_write(const char *dev, const char *cmd);
void   fh8632_stepper_reset(void);

/*
 * Fetch a live JPEG frame from local OpenIPC majestic HTTP endpoint.
 * Host/port/path default to 127.0.0.1:8080/image.jpg, overridable via env:
 *   FH8632_SNAP_HOST, FH8632_SNAP_PORT, FH8632_SNAP_PATH.
 * Strictly bounded by timeout_ms (<= 1500 ms recommended) and max_sz bytes.
 * Validates HTTP 200 OK and JPEG SOI (0xFF 0xD8).
 * Returns 0 on success (*out_len set), -1 on error/timeout.
 */
int fh8632_fetch_majestic_jpeg(uint8_t *buf, size_t max_sz, size_t *out_len, int timeout_ms);

#endif /* FH8632_HW_H */
