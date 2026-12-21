/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * hw3: the CSR8811's power and reset pins. The Linux hci_bcm driver powers
 * hw4/hw2's Broadcom part; the CSR8811 (no kernel driver; userspace brings it
 * up) needs the same pins driven by hand:
 *
 *   BT_PWR    PC22 (stock "GPIO_BT_PWR", GPIO 86): the module's supply
 *   BT_REG_ON PC19 (stock "bt_reg_on", GPIO 83):   out of reset, active high
 *
 *   fathom-btpower on     power it and take it out of reset; then stay
 *                         running holding the lines (fathom-bluetooth starts
 *                         it in the background), off when told:
 *   fathom-btpower off    put it back into reset and cut the power
 *
 * The lines stay requested while the process lives, so nothing else can take
 * them; on SIGTERM it drives both low first. The pins belong to the GPIOC
 * chip (gpio_line.h).
 */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gpio_line.h"

#define PIDFILE "/var/run/fathom-btpower.pid"

static volatile sig_atomic_t g_quit;

static void on_signal(int s)
{
    (void)s;
    g_quit = 1;
}

static int read_pid(void)
{
    FILE *f = fopen(PIDFILE, "r");
    if (!f) return 0;
    int pid = 0;
    if (fscanf(f, "%d", &pid) != 1) pid = 0;
    fclose(f);
    return pid;
}

int main(int argc, char **argv)
{
    if (argc != 2 || (strcmp(argv[1], "on") && strcmp(argv[1], "off"))) {
        fprintf(stderr, "usage: %s on|off\n", argv[0]);
        return 2;
    }

    if (!strcmp(argv[1], "off")) {
        int pid = read_pid();
        if (pid > 0) {
            kill(pid, SIGTERM);
            for (int i = 0; i < 20; i++) {       /* up to 1 s for the lines to go low */
                if (kill(pid, 0) != 0) break;
                usleep(50000);
            }
        }
        return 0;
    }

    /* (an earlier one still holding the lines: let it go) */
    int old = read_pid();
    if (old > 0 && old != getpid()) {
        kill(old, SIGTERM);
        usleep(150000);
    }

    int pwr = gpio_line_request("GPIOC", 22, 0, "fathom-btpower");
    if (pwr < 0) {
        fprintf(stderr, "btpower: BT_PWR: %s\n", pwr == -2 ? strerror(errno) : "no GPIOC chip");
        return 1;
    }
    int reg = gpio_line_request("GPIOC", 19, 0, "fathom-btpower");
    if (reg < 0) {
        fprintf(stderr, "btpower: BT_REG_ON: %s\n", reg == -2 ? strerror(errno) : "no GPIOC chip");
        return 1;
    }

    usleep(10000);                               /* supply first ... */
    gpio_line_set(pwr, 1);
    usleep(10000);                               /* ... then out of reset */
    gpio_line_set(reg, 1);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    FILE *f = fopen(PIDFILE, "w");
    if (f) {
        fprintf(f, "%d\n", (int)getpid());
        fclose(f);
    }

    printf("btpower: on\n");
    fflush(stdout);
    while (!g_quit) pause();

    /* back into reset, then the supply off */
    gpio_line_set(reg, 0);
    usleep(5000);
    gpio_line_set(pwr, 0);
    remove(PIDFILE);
    return 0;
}
