/* SPDX-License-Identifier: MIT */
/*
 * sd_init.c - Tiny (~25 KiB static ARMv6KZ) zero-flash microSD initramfs loader
 * for Xiaoyi Fullhan FH8632V2 (OpenIPC fh8833v100 Linux 3.0.8 + Fuss-Cam v1.0).
 *
 * Boot sequence (ZERO writes to SPI NOR flash):
 *   1. Mount /proc, /sys, /dev (devtmpfs) and wait up to 8 s for /dev/mmcblk0p1 (or p2/mmcblk0).
 *   2. Mount FAT32 partition rw at /sd and locate /sd/openipc_fuss/.
 *   3. Loop-mount rootfs.openipc-fuss-fh8632v2.squashfs (ro) at /ro.
 *   4. Loop-mount overlay.ext2 (rw) at /rw (fallback: tmpfs if absent/unmountable).
 *   5. Mount Linux 3.0.8 overlayfs (lowerdir=/ro,upperdir=/rw) at /newroot
 *      (fallback: loop-mount rootfs.openipc-fuss-fh8632v2.ext2 rw directly at /newroot).
 *   6. Move /dev, /proc, /sys, /sd into /newroot, free /init, switch_root, and
 *      exec /sbin/init directly (skipping OpenIPC flash /init so mtd5 is NEVER touched!).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/loop.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>

static void log_k(const char *fmt, ...) {
    va_list ap;
    fprintf(stderr, "[sd-init] ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
    fflush(stderr);
}

static void mkd(const char *p) {
    (void)mkdir(p, 0755);
}

static int loop_attach(const char *loopdev, int minor_num, const char *img_path, int ro) {
    struct stat st;
    if (stat(loopdev, &st) != 0) {
        (void)mknod(loopdev, S_IFBLK | 0600, makedev(7, (unsigned)minor_num));
    }
    int ffd = open(img_path, ro ? O_RDONLY : O_RDWR);
    if (ffd < 0) {
        log_k("open(%s) failed: %s", img_path, strerror(errno));
        return -1;
    }
    int lfd = open(loopdev, ro ? O_RDONLY : O_RDWR);
    if (lfd < 0) {
        log_k("open(%s) failed: %s", loopdev, strerror(errno));
        close(ffd);
        return -1;
    }
    if (ioctl(lfd, LOOP_SET_FD, ffd) != 0) {
        log_k("LOOP_SET_FD(%s -> %s) failed: %s", loopdev, img_path, strerror(errno));
        close(lfd);
        close(ffd);
        return -1;
    }
    struct loop_info64 info;
    memset(&info, 0, sizeof info);
    snprintf((char *)info.lo_file_name, LO_NAME_SIZE, "%s", img_path);
    info.lo_flags = ro ? LO_FLAGS_READ_ONLY : 0;
    (void)ioctl(lfd, LOOP_SET_STATUS64, &info);
    close(lfd);
    close(ffd);
    return 0;
}

static void loop_detach(const char *loop_dev) {
    int lfd = open(loop_dev, O_RDWR);
    if (lfd >= 0) {
        (void)ioctl(lfd, LOOP_CLR_FD, 0);
        close(lfd);
    }
}

static int mount_sd_partition(void) {
    const char *devs[] = { "/dev/mmcblk0p1", "/dev/mmcblk0p2", "/dev/mmcblk0" };
    for (int tries = 0; tries < 40; tries++) {
        for (size_t i = 0; i < sizeof(devs) / sizeof(devs[0]); i++) {
            struct stat st;
            if (stat(devs[i], &st) != 0) continue;
            if (mount(devs[i], "/sd", "vfat", MS_NOATIME, "shortname=mixed") == 0) {
                if (access("/sd/openipc_fuss/rootfs.openipc-fuss-fh8632v2.squashfs", R_OK) == 0 ||
                    access("/sd/openipc_fuss/rootfs.openipc-fuss-fh8632v2.ext2", R_OK) == 0) {
                    log_k("mounted %s (vfat) at /sd", devs[i]);
                    return 0;
                }
                if (umount("/sd") != 0) {
                    log_k("umount(/sd) failed: %s", strerror(errno));
                }
            }
        }
        usleep(200000);
    }
    return -1;
}

static void drop_rescue_shell(const char *reason, int post_chroot) {
    log_k("FATAL: %s", reason);
    for (;;) {
        const char *sh_path = NULL;
        int do_chroot_ro = 0;
        if (post_chroot && access("/bin/sh", X_OK) == 0) {
            sh_path = "/bin/sh";
        } else if (!post_chroot && access("/ro/bin/busybox", X_OK) == 0) {
            sh_path = "/bin/sh";
            do_chroot_ro = 1;
        }
        if (sh_path) {
            pid_t pid = fork();
            if (pid == 0) {
                if (do_chroot_ro) {
                    if (access("/ro/dev/null", F_OK) != 0)
                        (void)mount("/dev", "/ro/dev", NULL, MS_BIND, NULL);
                    if (access("/ro/proc/self", F_OK) != 0)
                        (void)mount("/proc", "/ro/proc", NULL, MS_BIND, NULL);
                    if (access("/ro/sys/kernel", F_OK) != 0)
                        (void)mount("/sys", "/ro/sys", NULL, MS_BIND, NULL);
                    if (chroot("/ro") != 0 || chdir("/") != 0) _exit(127);
                }
                char *argv[] = { "/bin/sh", NULL };
                execv(sh_path, argv);
                _exit(127);
            }
            if (pid > 0) {
                int st = 0;
                while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
                log_k("rescue shell exited; respawning in 5 s (power cycle to boot SPI NOR)");
                sleep(5);
                continue;
            }
        }
        log_k("no rescue shell available; idling (power cycle to boot SPI NOR)");
        sleep(60);
    }
}

int main(void) {
    mkd("/proc"); mkd("/sys"); mkd("/dev");
    mkd("/sd"); mkd("/ro"); mkd("/rw"); mkd("/newroot");

    if (mount("proc", "/proc", "proc", 0, NULL) != 0)
        log_k("warn: mount(/proc): %s", strerror(errno));
    if (mount("sysfs", "/sys", "sysfs", 0, NULL) != 0)
        log_k("warn: mount(/sys): %s", strerror(errno));
    if (mount("devtmpfs", "/dev", "devtmpfs", 0, NULL) != 0)
        log_k("warn: mount(/dev): %s", strerror(errno));

    /* Ensure console stdio (FDs 0,1,2) is always occupied so loop_attach never claims FD 2 */
    int cfd = open("/dev/console", O_RDWR);
    if (cfd < 0) cfd = open("/dev/null", O_RDWR);
    if (cfd >= 0) {
        dup2(cfd, 0); dup2(cfd, 1); dup2(cfd, 2);
        if (cfd > 2) close(cfd);
    }

    log_k("FH8632V2 zero-flash microSD boot starting (SPI NOR untouched)");
    if (mount_sd_partition() != 0) {
        drop_rescue_shell("could not find /openipc_fuss/ on /dev/mmcblk0p1|p2", 0);
    }

    int mounted_root = 0;
    int using_overlay = 0;
    const char *sq_path  = "/sd/openipc_fuss/rootfs.openipc-fuss-fh8632v2.squashfs";
    const char *ovl_path = "/sd/openipc_fuss/overlay.ext2";
    const char *ext_path = "/sd/openipc_fuss/rootfs.openipc-fuss-fh8632v2.ext2";

    /* Preferred path: mount our EXACT Stage-3 XZ+ARM-BCJ SquashFS + writable SD overlay.ext2 */
    if (access(sq_path, R_OK) == 0 && loop_attach("/dev/loop0", 0, sq_path, 1) == 0) {
        if (mount("/dev/loop0", "/ro", "squashfs", MS_RDONLY, NULL) == 0) {
            log_k("mounted SquashFS (%s) at /ro", sq_path);

            int rw_ok = 0;
            int loop1_attached = 0;
            if (access(ovl_path, R_OK | W_OK) == 0 && loop_attach("/dev/loop1", 1, ovl_path, 0) == 0) {
                loop1_attached = 1;
                if (mount("/dev/loop1", "/rw", "ext2", MS_NOATIME, NULL) == 0) {
                    log_k("mounted persistent overlay (%s) at /rw", ovl_path);
                    rw_ok = 1;
                } else {
                    log_k("overlay.ext2 mount failed (%s), falling back to tmpfs", strerror(errno));
                    loop_detach("/dev/loop1");
                    loop1_attached = 0;
                }
            }
            if (!rw_ok) {
                if (mount("tmpfs", "/rw", "tmpfs", 0, "mode=0755,size=8M") == 0) {
                    log_k("mounted tmpfs (8M) at /rw");
                    rw_ok = 1;
                }
            }

            if (rw_ok) {
                if (mount("overlayfs", "/newroot", "overlayfs", 0, "lowerdir=/ro,upperdir=/rw") == 0) {
                    log_k("mounted overlayfs (lower=/ro, upper=/rw) at /newroot");
                    mounted_root = 1;
                    using_overlay = 1;
                } else {
                    log_k("overlayfs mount failed: %s", strerror(errno));
                    (void)umount("/rw");
                    if (loop1_attached) loop_detach("/dev/loop1");
                }
            }
            if (!mounted_root) {
                (void)umount("/ro");
                loop_detach("/dev/loop0");
            }
        } else {
            log_k("squashfs mount failed: %s", strerror(errno));
            loop_detach("/dev/loop0");
        }
    }

    /* Clean fallback: loop-mount ext2 rootfs directly if SquashFS/overlayfs failed */
    if (!mounted_root && access(ext_path, R_OK | W_OK) == 0) {
        log_k("falling back to direct ext2 rootfs (%s)", ext_path);
        if (loop_attach("/dev/loop2", 2, ext_path, 0) == 0) {
            if (mount("/dev/loop2", "/newroot", "ext2", MS_NOATIME, NULL) == 0) {
                log_k("mounted ext2 rootfs directly at /newroot");
                mounted_root = 1;
            } else {
                log_k("ext2 rootfs mount failed: %s", strerror(errno));
                loop_detach("/dev/loop2");
            }
        }
    }

    if (!mounted_root) {
        drop_rescue_shell("failed to mount SquashFS+overlayfs and ext2 fallback", 0);
    }

    /* Hand off mounts to /newroot (including /ro and /rw so overlay.ext2 can be cleanly synced/unmounted) */
    mkd("/newroot/dev"); mkd("/newroot/proc"); mkd("/newroot/sys");
    mkd("/newroot/mnt"); mkd("/newroot/mnt/sd"); mkd("/newroot/overlay"); mkd("/newroot/rom");
    if (mount("/dev",  "/newroot/dev",    NULL, MS_MOVE, NULL) != 0) log_k("warn: move /dev failed");
    if (mount("/proc", "/newroot/proc",   NULL, MS_MOVE, NULL) != 0) log_k("warn: move /proc failed");
    if (mount("/sys",  "/newroot/sys",    NULL, MS_MOVE, NULL) != 0) log_k("warn: move /sys failed");
    if (mount("/sd",   "/newroot/mnt/sd", NULL, MS_MOVE, NULL) != 0) log_k("warn: move /sd failed");
    if (using_overlay) {
        if (mount("/ro", "/newroot/rom",     NULL, MS_MOVE, NULL) != 0) log_k("warn: move /ro failed");
        if (mount("/rw", "/newroot/overlay", NULL, MS_MOVE, NULL) != 0) log_k("warn: move /rw failed");
    }

    /* Free our initramfs binary before switching root */
    (void)unlink("/init");

    if (chdir("/newroot") != 0 ||
        mount(".", "/", NULL, MS_MOVE, NULL) != 0 ||
        chroot(".") != 0 ||
        chdir("/") != 0) {
        drop_rescue_shell("switch_root failed", 0);
    }

    log_k("switching to /sbin/init (OpenIPC + Fuss-Cam userspace)");
    char *init_argv[] = { "/sbin/init", NULL };
    char *init_envp[] = { "HOME=/", "TERM=vt100", "PATH=/sbin:/usr/sbin:/bin:/usr/bin", NULL };
    execve("/sbin/init", init_argv, init_envp);
    drop_rescue_shell("execve(/sbin/init) failed", 1);
    return 1;
}
