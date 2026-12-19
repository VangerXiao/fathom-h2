/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * A file as a block device, for trying exFAT on an H2 whose own card is FAT32:
 * the system's busybox has no losetup (nothing on the player needs one), and
 * the kernel's loop driver is a module that isn't on the card (loop.ko, from
 * the build tree: buildroot/external/board/h2/linux.fragment).
 *
 *   insmod loop.ko
 *   loopdev attach IMAGE       prints /dev/loopN (made if /dev has none)
 *   loopdev detach /dev/loopN
 *
 * Then: mount -t exfat -o rw,noatime,dirsync,errors=continue /dev/loopN DIR
 */
#include <fcntl.h>
#include <linux/loop.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "attach")) {
        int ctl = open("/dev/loop-control", O_RDWR);
        if (ctl < 0) { perror("/dev/loop-control (insmod loop.ko first)"); return 1; }
        int n = ioctl(ctl, LOOP_CTL_GET_FREE);
        close(ctl);
        if (n < 0) { perror("LOOP_CTL_GET_FREE"); return 1; }
        char dev[32];
        snprintf(dev, sizeof dev, "/dev/loop%d", n);
        struct stat st;
        if (stat(dev, &st) && mknod(dev, S_IFBLK | 0600, makedev(7, n))) { perror(dev); return 1; }   /* (no devtmpfs entry yet) */
        int img = open(argv[2], O_RDWR), lp = open(dev, O_RDWR);
        if (img < 0) { perror(argv[2]); return 1; }
        if (lp < 0) { perror(dev); return 1; }
        if (ioctl(lp, LOOP_SET_FD, img)) { perror("LOOP_SET_FD"); return 1; }
        struct loop_info64 li;
        memset(&li, 0, sizeof li);
        snprintf((char *)li.lo_file_name, LO_NAME_SIZE, "%s", argv[2]);
        if (ioctl(lp, LOOP_SET_STATUS64, &li)) { perror("LOOP_SET_STATUS64"); ioctl(lp, LOOP_CLR_FD, 0); return 1; }
        puts(dev);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "detach")) {
        int lp = open(argv[2], O_RDWR);
        if (lp < 0) { perror(argv[2]); return 1; }
        if (ioctl(lp, LOOP_CLR_FD, 0)) { perror("LOOP_CLR_FD"); return 1; }
        return 0;
    }
    fprintf(stderr, "usage: %s attach IMAGE | detach /dev/loopN\n", argv[0]);
    return 2;
}
