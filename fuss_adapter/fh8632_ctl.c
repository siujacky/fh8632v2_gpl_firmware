/* SPDX-License-Identifier: MIT */
/*
 * fh8632_ctl.c - Standalone hardware control CLI for Fullhan FH8632V2 (OpenIPC)
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "fh8632_hw.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void usage(void) {
    fprintf(stderr,
            "usage: fh8632-ctl <cmd> [args...]\n"
            "  gpio <num> <0|1|get>       read/write Fullhan sysfs GPIO\n"
            "  ir <on|off>                IR LED (GPIO%d)\n"
            "  white <on|off>             White/status LED (GPIO%d)\n"
            "  alarm <on|off>             Alarm/red LED (GPIO%d)\n"
            "  pa <on|off>                Speaker PA / mux (GPIO%d)\n"
            "  ircut <day|night>          IR-Cut filter pulse (GPIO%d/%d)\n"
            "  ptz <pan|tilt> <steps> [us] step motor test via /dev/fh_pwm\n"
            "  snap <outfile.jpg>         fetch live JPEG from majestic\n",
            FH8632_GPIO_IR_LED, FH8632_GPIO_WHITE_LED, FH8632_GPIO_ALARM_LED,
            FH8632_GPIO_PTZ_MUX, FH8632_GPIO_IRCUT_A, FH8632_GPIO_IRCUT_B);
}

static int parse_on_off(const char *s) {
    if (!strcmp(s, "1") || !strcmp(s, "on") || !strcmp(s, "high")) return 1;
    if (!strcmp(s, "0") || !strcmp(s, "off") || !strcmp(s, "low")) return 0;
    return -1;
}

int main(int argc, char **argv) {
    if (argc < 2) { usage(); return 2; }

    if (!strcmp(argv[1], "gpio") && argc == 4) {
        int pin = atoi(argv[2]);
        if (!strcmp(argv[3], "get")) {
            int v = 0;
            if (fh8632_gpio_read(pin, &v) != 0) {
                fprintf(stderr, "gpio%d read failed: %s\n", pin, strerror(errno));
                return 1;
            }
            printf("%d\n", v);
            return 0;
        }
        int v = parse_on_off(argv[3]);
        if (v < 0) { usage(); return 2; }
        if (fh8632_gpio_write(pin, v) != 0) {
            fprintf(stderr, "gpio%d write failed: %s\n", pin, strerror(errno));
            return 1;
        }
        return 0;
    }

    if (argc == 3 && (!strcmp(argv[1], "ir") || !strcmp(argv[1], "white") ||
                      !strcmp(argv[1], "alarm") || !strcmp(argv[1], "pa"))) {
        int v = parse_on_off(argv[2]);
        if (v < 0) { usage(); return 2; }
        int pin = !strcmp(argv[1], "ir")    ? FH8632_GPIO_IR_LED :
                  !strcmp(argv[1], "white") ? FH8632_GPIO_WHITE_LED :
                  !strcmp(argv[1], "alarm") ? FH8632_GPIO_ALARM_LED :
                                              FH8632_GPIO_PTZ_MUX;
        if (fh8632_gpio_write(pin, v) != 0) {
            fprintf(stderr, "%s (GPIO%d) failed: %s\n", argv[1], pin, strerror(errno));
            return 1;
        }
        return 0;
    }

    if (!strcmp(argv[1], "ircut") && argc == 3) {
        int night = !strcmp(argv[2], "night") ? 1 : !strcmp(argv[2], "day") ? 0 : -1;
        if (night < 0) { usage(); return 2; }
        return fh8632_ircut_set(night) == 0 ? 0 : 1;
    }

    if (!strcmp(argv[1], "ptz") && (argc == 4 || argc == 5)) {
        const char *dev = !strcmp(argv[2], "pan")  ? "/dev/stepper1" :
                          !strcmp(argv[2], "tilt") ? "/dev/stepper0" : NULL;
        if (!dev) { usage(); return 2; }
        long steps = strtol(argv[3], NULL, 10);
        unsigned us = (argc == 5) ? (unsigned)strtoul(argv[4], NULL, 10) : 1500u;
        char cmd[64], st[128];
        snprintf(cmd, sizeof cmd, "2 %ld,%u", steps, us);
        if (!fh8632_stepper_write(dev, cmd)) {
            fprintf(stderr, "ptz write failed\n");
            return 1;
        }
        /* Wait until idle (bounded to 15 s) */
        for (int i = 0; i < 300; i++) {
            fh8632_stepper_read(dev, st, sizeof st);
            if (!strstr(st, "moving")) {
                fputs(st, stdout);
                return 0;
            }
            usleep(50000);
        }
        fh8632_stepper_write(dev, "3");
        fprintf(stderr, "ptz move timed out\n");
        return 1;
    }

    if (!strcmp(argv[1], "snap") && argc == 3) {
        uint8_t *buf = malloc(FH8632_SNAP_MAX_BYTES);
        if (!buf) return 1;
        size_t len = 0;
        int rc = fh8632_fetch_majestic_jpeg(buf, FH8632_SNAP_MAX_BYTES, &len, 1500);
        if (rc != 0) {
            free(buf);
            fprintf(stderr, "snapshot fetch failed\n");
            return 1;
        }
        FILE *f = fopen(argv[2], "wb");
        if (!f) { free(buf); perror("fopen"); return 1; }
        size_t w = fwrite(buf, 1, len, f);
        fclose(f);
        free(buf);
        if (w != len) { fprintf(stderr, "short write\n"); return 1; }
        printf("saved %zu bytes to %s\n", len, argv[2]);
        return 0;
    }

    usage();
    return 2;
}
