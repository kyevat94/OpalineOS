/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * loadkeys: chooses the keyboard layout of the text terminal (stage E8.2).
 *
 *     loadkeys            prints the current layout and the available ones
 *     loadkeys NAME       switches to NAME (us, us-intl, abnt2, ...: the files of assets/keymaps)
 *
 * The layouts are tables inside the kernel, built from assets/keymaps; this program only names one
 * (the terminal's TIOC_KEYMAP_* ioctls). The layout it sets is the whole system's until the next
 * change. Exit codes: 0 done, 1 no such layout, 2 the terminal cannot be reached or the usage is wrong.
 */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define KEYMAP_NAME_MAX 32
#define KEYMAP_LIST_MAX 256
#define TIOC_KEYMAP_SET _IOW('O', 1, char[KEYMAP_NAME_MAX])
#define TIOC_KEYMAP_GET _IOR('O', 2, char[KEYMAP_NAME_MAX])
#define TIOC_KEYMAP_LIST _IOR('O', 3, char[KEYMAP_LIST_MAX])

int main(int argc, char **argv)
{
    if (argc > 2) {
        fprintf(stderr, "usage: loadkeys [NAME]\n");
        return 2;
    }
    int fd = open("/dev/console", O_RDWR);
    if (fd < 0) {
        perror("loadkeys: /dev/console");
        return 2;
    }
    char list[KEYMAP_LIST_MAX];
    if (ioctl(fd, TIOC_KEYMAP_LIST, list) != 0) {
        perror("loadkeys: the terminal has no layouts");
        return 2;
    }
    if (argc == 2) {
        char name[KEYMAP_NAME_MAX] = {0};
        strncpy(name, argv[1], sizeof name - 1);
        if (strlen(argv[1]) >= sizeof name || ioctl(fd, TIOC_KEYMAP_SET, name) != 0) {
            fprintf(stderr, "loadkeys: %s: no such layout; available:\n%s", argv[1], list);
            return 1;
        }
        printf("loadkeys: %s\n", name);
        return 0;
    }
    char name[KEYMAP_NAME_MAX] = {0};
    if (ioctl(fd, TIOC_KEYMAP_GET, name) != 0) {
        perror("loadkeys: the terminal has no layouts");
        return 2;
    }
    printf("current: %s\navailable:\n%s", name, list);
    return 0;
}
