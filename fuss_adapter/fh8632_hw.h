/* SPDX-License-Identifier: MIT */
/*
 * fh8632_hw.h - Clean-room hardware adapter for Fullhan FH8632V2 (OpenIPC fh8833v100)
 *
 * Verified dual-motor PTZ architecture (from stock Xiaoyi FH8632V2 hw_ver[8]=='1'
 * boot dmesg + pwmv2-fullhan.ko + gpio_wave.ko + dispatch disassembly):
 *   1. Pan  (/dev/stepper1, 3680 half-steps): Fullhan hardware PWM (/dev/fh_pwm)
 *      4-phase quadrature burst on PWM1 (PAD22), PWM2 (PAD23), PWM4 (PAD28),
 *      PWM5 (PAD29), 8 half-steps per cycle, >= 10 ms period, 37.5% duty.
 *   2. Tilt (/dev/stepper0, 1040 half-steps): Dedicated 4-GPIO 8-phase half-step
 *      wave driver on GPIO46 (PAD32), GPIO41 (PAD26), GPIO34 (PAD17),
 *      GPIO17 (PAD18), >= 1150 us/half-step, coils de-energized on stop.
 *   3. Sysfs GPIO helper supporting both Fullhan's uppercase /sys/class/gpio/GPIO<N>
 *      and standard Linux /sys/class/gpio/gpio<N>.
 *   4. Bounded, non-blocking HTTP JPEG snapshot fetcher against local OpenIPC
 *      majestic (http://127.0.0.1:8080/image.jpg).
 */
#ifndef FH8632_HW_H
#define FH8632_HW_H

#include <stddef.h>
#include <stdint.h>

/* Verified FH8632V2 Xiaoyi board GPIOs (from factory hw_info + boot dmesg) */
#define FH8632_GPIO_ALARM_LED   3
#define FH8632_GPIO_SENSOR_RST  13
#define FH8632_GPIO_BUTTON      255 /* SADC ADC button (PAD22/GPIO16 is Pan PWM1[2]) */
#define FH8632_GPIO_WHITE_LED   22
#define FH8632_GPIO_IR_LED      24
#define FH8632_GPIO_IRCUT_A     42  /* Note: shares PAD28 with PWM4[1] on hw_ver[8]=='1' */
#define FH8632_GPIO_IRCUT_B     43  /* Note: shares PAD29 with PWM5[1] on hw_ver[8]=='1' */
#define FH8632_GPIO_AUDIO_PA    61  /* CPLD_PERIPH port_audio_enable=61 */
#define FH8632_GPIO_PTZ_MUX     FH8632_GPIO_AUDIO_PA /* Backwards-compatible alias */

/* Verified Tilt stepper motor 4-coil GPIOs (8-phase half-step wave) */
#define FH8632_GPIO_TILT_A      46  /* PAD32 */
#define FH8632_GPIO_TILT_B      41  /* PAD26 */
#define FH8632_GPIO_TILT_C      34  /* PAD17 */
#define FH8632_GPIO_TILT_D      17  /* PAD18 */

/*
 * Factory PTZ calibration settings extracted from stock Xiaoyi hw_ver + dispatch + dmesg:
 *   hw[23:27]="3680" -> Pan travel = 3680 half-steps (460 x 8-phase PWM cycles)
 *   hw[27:31]="1040" -> Tilt travel = 1040 half-steps (130 x 8-phase GPIO cycles; hw[55:57]="99")
 *   hw[47]='9'       -> Pan speed = 10 ms/cycle = 1250 us/half-step (4.60 s full sweep)
 *   hw[57:60]="115"  -> Tilt speed = 1180 us/half-step UP (+30 us vs gravity), 1150 us DOWN
 *   hw[10:12]="55"   -> Default Pan home = 55% from RIGHT stop (253 pulses = -0.10 normalized)
 *   hw[9]='1'        -> Default Tilt home = 10% above DOWN/level stop (-0.80 normalized)
 */
#define FH8632_PAN_TOTAL_STEPS   3680L
#define FH8632_TILT_TOTAL_STEPS  1040L
#define FH8632_PAN_CAL_US        1250u
#define FH8632_TILT_UP_US_MIN    1180u
#define FH8632_TILT_DOWN_US_MIN  1150u
#define FH8632_HOME_PAN_NORM     (-0.10)
#define FH8632_HOME_TILT_NORM    (-0.80)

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
 *   fh8632_stepper_reset: stops hardware motors and resets internal state (for unit tests).
 */
size_t fh8632_stepper_read(const char *dev, char *buf, size_t sz);
int    fh8632_stepper_write(const char *dev, const char *cmd);
void   fh8632_stepper_reset(void);

/*
 * Fetch a live JPEG frame from local OpenIPC majestic HTTP endpoint.
 * Host/port/path default to 127.0.0.1:8080/image.jpg, overridable via env:
 *   FH8632_SNAP_HOST, FH8632_SNAP_PORT, FH8632_SNAP_PATH.
 * Strictly bounded by timeout_ms (<= 1500 ms recommended) and max_sz bytes.
 * Validates HTTP 200 OK and JPEG SOI (0xFF 0xD8) + EOI (0xFF 0xD9).
 * Returns 0 on success (*out_len set), -1 on error/timeout.
 */
int fh8632_fetch_majestic_jpeg(uint8_t *buf, size_t max_sz, size_t *out_len, int timeout_ms);

#endif /* FH8632_HW_H */
