/* SPDX-License-Identifier: MIT */
/*
 * test_fh8632_hw.c - ASan/UBSan + ARMv6KZ QEMU unit tests for fh8632_hw.c
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "fh8632_hw.h"

#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_pass = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); exit(1); } \
    g_pass++; \
} while (0)

static void wait_idle(const char *dev, char *buf, size_t sz) {
    for (int i = 0; i < 400; i++) {
        size_t n = fh8632_stepper_read(dev, buf, sz);
        CHECK(n > 0, "stepper_read succeeds");
        if (!strstr(buf, "moving")) return;
        usleep(2000);
    }
    fprintf(stderr, "FAIL: stepper %s stuck moving: %s\n", dev, buf);
    exit(1);
}

static void test_stepper(void) {
    setenv("FH8632_HW_MOCK", "1", 1);
    setenv("FH8632_MOCK_SPEEDUP", "100", 1);
    fh8632_stepper_reset();

    char b[128];
    long pos = 999, lo = 0, hi = 0;
    char st[16] = "";

    /* Initial state: idle, unlimited [-2147483648, 2147483647] */
    CHECK(fh8632_stepper_read("/dev/stepper1", b, sizeof b) > 0, "initial pan read");
    CHECK(sscanf(b, "pos: %ld, status: %15[a-z], limits: [%ld, %ld]", &pos, st, &lo, &hi) == 4, "parse initial pan");
    CHECK(pos == 0 && !strcmp(st, "idle") && lo < -1000000L && hi > 1000000L, "initial pan unlimited idle");

    /* Invalid device / commands rejected */
    CHECK(fh8632_stepper_read("/dev/invalid", b, sizeof b) == 0, "invalid dev read");
    CHECK(fh8632_stepper_write("/dev/stepper1", "9 100") == 0, "invalid cmd rejected");
    CHECK(fh8632_stepper_write("/dev/stepper1", "") == 0, "empty cmd rejected");

    /* Full onvifd-style calibration sequence on pan (3680 steps) */
    CHECK(fh8632_stepper_write("/dev/stepper1", "5 0") == 1, "clear limits");
    CHECK(fh8632_stepper_write("/dev/stepper1", "2 3680,1500") == 1, "pan to +stop");
    wait_idle("/dev/stepper1", b, sizeof b);
    CHECK(sscanf(b, "pos: %ld, status: %15[a-z]", &pos, st) == 2 && pos == 3680 && !strcmp(st, "idle"), "pan reached +3680");

    CHECK(fh8632_stepper_write("/dev/stepper1", "2 -1840,1500") == 1, "pan to mid");
    wait_idle("/dev/stepper1", b, sizeof b);
    CHECK(sscanf(b, "pos: %ld", &pos) == 1 && pos == 1840, "pan reached mid 1840");

    CHECK(fh8632_stepper_write("/dev/stepper1", "4") == 1, "zero pan");
    CHECK(fh8632_stepper_write("/dev/stepper1", "5 3680") == 1, "set pan span 3680");
    CHECK(fh8632_stepper_read("/dev/stepper1", b, sizeof b) > 0, "read pan after cal");
    CHECK(sscanf(b, "pos: %ld, status: %15[a-z], limits: [%ld, %ld]", &pos, st, &lo, &hi) == 4, "parse pan after cal");
    CHECK(pos == 0 && lo == -1840 && hi == 1840, "pan calibrated [-1840, 1840]");

    /* Clamping check beyond limits */
    CHECK(fh8632_stepper_write("/dev/stepper1", "2 5000,1000") == 1, "over-limit move");
    wait_idle("/dev/stepper1", b, sizeof b);
    CHECK(sscanf(b, "pos: %ld", &pos) == 1 && pos == 1840, "pan clamped at +1840");

    /* Simultaneous independent pan + tilt motion (dual motors: PWM Pan + GPIO Tilt) */
    CHECK(fh8632_stepper_write("/dev/stepper0", "5 1040") == 1, "set tilt span 1040");
    CHECK(fh8632_stepper_write("/dev/stepper1", "2 -1840,1500") == 1, "pan back to 0");
    CHECK(fh8632_stepper_write("/dev/stepper0", "2 400,1500") == 1, "tilt simultaneous to +400");
    wait_idle("/dev/stepper1", b, sizeof b);
    CHECK(sscanf(b, "pos: %ld", &pos) == 1 && pos == 0, "pan finished at 0");
    wait_idle("/dev/stepper0", b, sizeof b);
    CHECK(sscanf(b, "pos: %ld", &pos) == 1 && pos == 400, "tilt finished concurrently at +400");

    /* Mid-move stop ('3') */
    setenv("FH8632_MOCK_SPEEDUP", "1", 1);
    CHECK(fh8632_stepper_write("/dev/stepper1", "2 1000,2000") == 1, "slow pan move");
    usleep(30000);
    CHECK(fh8632_stepper_write("/dev/stepper1", "3") == 1, "stop mid-move");
    CHECK(fh8632_stepper_read("/dev/stepper1", b, sizeof b) > 0, "read after stop");
    CHECK(sscanf(b, "pos: %ld, status: %15[a-z]", &pos, st) == 2 && !strcmp(st, "idle") && pos >= 0 && pos < 1000,
          "stopped cleanly before target");
    printf("PASS: stepper PTZ protocol + independent dual axes + clamping + stop\n");
}

static void test_tilt_gpio_worker(void) {
    char tmpl[] = "/tmp/fh8632_tilt_XXXXXX";
    char *root = mkdtemp(tmpl);
    CHECK(root != NULL, "mkdtemp tilt gpio root");

    const int pins[4] = {
        FH8632_GPIO_TILT_A, FH8632_GPIO_TILT_B, FH8632_GPIO_TILT_C, FH8632_GPIO_TILT_D
    };
    for (int i = 0; i < 4; i++) {
        char d[256], f[280];
        snprintf(d, sizeof d, "%s/GPIO%d", root, pins[i]);
        CHECK(mkdir(d, 0755) == 0, "mkdir tilt GPIO");
        snprintf(f, sizeof f, "%s/direction", d);
        FILE *fp = fopen(f, "w"); CHECK(fp != NULL, "create tilt direction"); fclose(fp);
        snprintf(f, sizeof f, "%s/value", d);
        fp = fopen(f, "w"); CHECK(fp != NULL, "create tilt value"); fputs("1\n", fp); fclose(fp);
    }

    setenv("FH8632_GPIO_ROOT", root, 1);
    setenv("FH8632_HW_MOCK", "1", 1);
    setenv("FH8632_TILT_GPIO_LIVE", "1", 1);
    setenv("FH8632_MOCK_SPEEDUP", "30", 1);
    fh8632_stepper_reset();

    char b[128];
    long pos = 0;
    char st[16] = "";

    /* Forward +24 half-steps, then reverse -16 half-steps -> net +8 */
    CHECK(fh8632_stepper_write("/dev/stepper0", "5 1040") == 1, "tilt live set limits");
    CHECK(fh8632_stepper_write("/dev/stepper0", "2 24,1500") == 1, "tilt live +24");
    wait_idle("/dev/stepper0", b, sizeof b);
    CHECK(sscanf(b, "pos: %ld, status: %15[a-z]", &pos, st) == 2 && pos == 24 && !strcmp(st, "idle"),
          "tilt live reached +24");

    /* Coils MUST be de-energized (0,0,0,0) after completion */
    for (int i = 0; i < 4; i++) {
        int v = -1;
        CHECK(fh8632_gpio_read(pins[i], &v) == 0 && v == 0, "tilt coil de-energized after move");
    }

    CHECK(fh8632_stepper_write("/dev/stepper0", "2 -16,1500") == 1, "tilt live -16");
    wait_idle("/dev/stepper0", b, sizeof b);
    CHECK(sscanf(b, "pos: %ld, status: %15[a-z]", &pos, st) == 2 && pos == 8 && !strcmp(st, "idle"),
          "tilt live reached +8");

    /* Mid-move stop ('3') cancels worker cleanly and de-energizes all 4 coils */
    setenv("FH8632_MOCK_SPEEDUP", "1", 1);
    CHECK(fh8632_stepper_write("/dev/stepper0", "2 500,2000") == 1, "tilt live long move");
    usleep(25000);
    CHECK(fh8632_stepper_write("/dev/stepper0", "3") == 1, "tilt live stop mid-move");
    CHECK(fh8632_stepper_read("/dev/stepper0", b, sizeof b) > 0, "tilt live read after stop");
    CHECK(sscanf(b, "pos: %ld, status: %15[a-z]", &pos, st) == 2 && !strcmp(st, "idle") && pos >= 8 && pos < 508,
          "tilt live stopped cleanly before target");
    for (int i = 0; i < 4; i++) {
        int v = -1;
        CHECK(fh8632_gpio_read(pins[i], &v) == 0 && v == 0, "tilt coil de-energized after stop");
    }

    fh8632_stepper_reset();
    unsetenv("FH8632_TILT_GPIO_LIVE");
    unsetenv("FH8632_GPIO_ROOT");
    char cmd[320];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
    CHECK(system(cmd) == 0, "cleanup temp tilt gpio root");
    printf("PASS: Tilt 4-GPIO 8-phase worker (GPIO46/41/34/17 stepping + stop + 0,0,0,0 de-energize)\n");
}

static void test_gpio_sysfs(void) {
    char tmpl[] = "/tmp/fh8632_gpio_XXXXXX";
    char *root = mkdtemp(tmpl);
    CHECK(root != NULL, "mkdtemp gpio root");
    setenv("FH8632_GPIO_ROOT", root, 1);

    /* Case 1: Fullhan uppercase GPIO24 */
    char d1[256], f1[280];
    snprintf(d1, sizeof d1, "%s/GPIO24", root);
    CHECK(mkdir(d1, 0755) == 0, "mkdir GPIO24");
    snprintf(f1, sizeof f1, "%s/direction", d1);
    FILE *fp = fopen(f1, "w"); CHECK(fp != NULL, "create GPIO24/direction"); fclose(fp);
    snprintf(f1, sizeof f1, "%s/value", d1);
    fp = fopen(f1, "w"); CHECK(fp != NULL, "create GPIO24/value"); fputs("0\n", fp); fclose(fp);

    CHECK(fh8632_gpio_write(24, 1) == 0, "write uppercase GPIO24=1");
    int v = -1;
    CHECK(fh8632_gpio_read(24, &v) == 0 && v == 1, "read uppercase GPIO24==1");

    /* Case 2: standard lowercase gpio22 */
    char d2[256], f2[280];
    snprintf(d2, sizeof d2, "%s/gpio22", root);
    CHECK(mkdir(d2, 0755) == 0, "mkdir gpio22");
    snprintf(f2, sizeof f2, "%s/direction", d2);
    fp = fopen(f2, "w"); CHECK(fp != NULL, "create gpio22/direction"); fclose(fp);
    snprintf(f2, sizeof f2, "%s/value", d2);
    fp = fopen(f2, "w"); CHECK(fp != NULL, "create gpio22/value"); fputs("1\n", fp); fclose(fp);

    CHECK(fh8632_gpio_write(22, 0) == 0, "write lowercase gpio22=0");
    CHECK(fh8632_gpio_read(22, &v) == 0 && v == 0, "read lowercase gpio22==0");

    /* Out-of-range rejected */
    CHECK(fh8632_gpio_write(-1, 1) == -1 && fh8632_gpio_write(999, 1) == -1, "invalid gpio rejected");

    /* Cleanup */
    char cmd[320];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
    CHECK(system(cmd) == 0, "cleanup temp gpio root");
    printf("PASS: sysfs GPIO (both Fullhan GPIO<N> and Linux gpio<N>)\n");
}

static pid_t run_mock_http_once(int listen_fd, const uint8_t *resp, size_t resp_len, int delay_ms) {
    pid_t pid = fork();
    CHECK(pid >= 0, "fork mock http");
    if (pid == 0) {
        int cfd = accept(listen_fd, NULL, NULL);
        if (cfd >= 0) {
            char req[512];
            (void)recv(cfd, req, sizeof req, 0);
            if (delay_ms > 0) usleep((useconds_t)delay_ms * 1000u);
            size_t off = 0;
            while (off < resp_len) {
                ssize_t w = send(cfd, resp + off, resp_len - off, MSG_NOSIGNAL);
                if (w <= 0) break;
                off += (size_t)w;
            }
            close(cfd);
        }
        _exit(0);
    }
    return pid;
}

static void test_snapshot_http(void) {
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(lfd >= 0, "create mock majestic socket");
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = 0;
    CHECK(bind(lfd, (struct sockaddr *)&sa, sizeof sa) == 0, "bind loopback");
    CHECK(listen(lfd, 4) == 0, "listen");
    socklen_t sl = sizeof sa;
    CHECK(getsockname(lfd, (struct sockaddr *)&sa, &sl) == 0, "getsockname");

    char pstr[16];
    snprintf(pstr, sizeof pstr, "%u", (unsigned)ntohs(sa.sin_port));
    setenv("FH8632_SNAP_HOST", "127.0.0.1", 1);
    setenv("FH8632_SNAP_PORT", pstr, 1);
    setenv("FH8632_SNAP_PATH", "/image.jpg", 1);

    uint8_t out[1024];
    size_t out_len = 0;

    /* 1. Valid JPEG 200 OK */
    const uint8_t ok_resp[] =
        "HTTP/1.0 200 OK\r\nContent-Type: image/jpeg\r\n\r\n"
        "\xFF\xD8\xFF\xE0\x00\x10JFIF\x00\x01\x01\x00\xFF\xD9";
    run_mock_http_once(lfd, ok_resp, sizeof ok_resp - 1, 0);
    CHECK(fh8632_fetch_majestic_jpeg(out, sizeof out, &out_len, 1000) == 0, "valid JPEG 200 OK");
    CHECK(out_len == 16 && out[0] == 0xFF && out[1] == 0xD8 && out[15] == 0xD9, "JPEG bytes intact");
    wait(NULL);

    /* 2. HTTP 503 rejected */
    const uint8_t err_resp[] = "HTTP/1.0 503 Service Unavailable\r\n\r\nnot ready";
    run_mock_http_once(lfd, err_resp, sizeof err_resp - 1, 0);
    CHECK(fh8632_fetch_majestic_jpeg(out, sizeof out, &out_len, 1000) == -1, "HTTP 503 rejected");
    wait(NULL);

    /* 3. Non-JPEG payload rejected */
    const uint8_t bad_jpg[] = "HTTP/1.0 200 OK\r\n\r\n<html>not a jpeg</html>";
    run_mock_http_once(lfd, bad_jpg, sizeof bad_jpg - 1, 0);
    CHECK(fh8632_fetch_majestic_jpeg(out, sizeof out, &out_len, 1000) == -1, "non-JPEG rejected");
    wait(NULL);

    /* 4. Oversized payload rejected */
    run_mock_http_once(lfd, ok_resp, sizeof ok_resp - 1, 0);
    CHECK(fh8632_fetch_majestic_jpeg(out, 64, &out_len, 1000) == 0, "fits in 64 bytes");
    wait(NULL);
    uint8_t big[300];
    memcpy(big, "HTTP/1.0 200 OK\r\n\r\n", 19);
    big[19] = 0xFF; big[20] = 0xD8;
    memset(big + 21, 0xAA, sizeof big - 21);
    run_mock_http_once(lfd, big, sizeof big, 0);
    CHECK(fh8632_fetch_majestic_jpeg(out, 128, &out_len, 1000) == -1, "oversized JPEG rejected");
    wait(NULL);

    /* 5. Truncated JPEG (missing EOI 0xFF 0xD9) rejected */
    const uint8_t trunc_jpg[] = "HTTP/1.0 200 OK\r\n\r\n\xFF\xD8\xFF\xE0\x00\x10JFIF";
    run_mock_http_once(lfd, trunc_jpg, sizeof trunc_jpg - 1, 0);
    CHECK(fh8632_fetch_majestic_jpeg(out, sizeof out, &out_len, 1000) == -1, "truncated JPEG rejected");
    wait(NULL);

    /* 6. CRLF injection in FH8632_SNAP_PATH rejected */
    setenv("FH8632_SNAP_PATH", "/image.jpg\r\nX-Injected: 1", 1);
    CHECK(fh8632_fetch_majestic_jpeg(out, sizeof out, &out_len, 1000) == -1, "CRLF snap path rejected");
    setenv("FH8632_SNAP_PATH", "/image.jpg", 1);

    /* 7. Timeout respected */
    run_mock_http_once(lfd, ok_resp, sizeof ok_resp - 1, 400);
    CHECK(fh8632_fetch_majestic_jpeg(out, sizeof out, &out_len, 100) == -1, "timeout enforced");
    wait(NULL);

    close(lfd);
    printf("PASS: majestic HTTP JPEG snapshot fetcher (200/503/SOI/EOI/CRLF/size/timeout)\n");
}

int main(void) {
    test_stepper();
    test_tilt_gpio_worker();
    test_gpio_sysfs();
    test_snapshot_http();
    printf("ALL FH8632_HW TESTS PASSED (%d checks)\n", g_pass);
    return 0;
}
