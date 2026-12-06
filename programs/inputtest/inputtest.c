/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * inputtest: exercises the evdev input devices /dev/input/event0 (PS/2 keyboard) and
 * /dev/input/event1 (PS/2 wheel mouse) from user space (stage E8.1).
 *
 * It opens both devices non-blocking, prints their ioctl identity, checks that an unprivileged
 * process (uid/gid 1000) cannot open event0, then prints every event it reads as
 * "event <N> type=<t> code=<c> value=<v>" until KEY_ESC is released on event0. It holds
 * EVIOCGRAB on event0 meanwhile, and at the end reports whether any key reached the terminal
 * (a grab must keep them from it, as on Linux).
 * Exit codes: 0 done, 1 open failed, 2 timeout (30 s without finishing), 3 poll failed.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* musl has no <linux/input.h>: the parts used here, as the Linux ABI defines them */
struct input_event {
    struct { int64_t tv_sec; int64_t tv_usec; } time;
    uint16_t type;
    uint16_t code;
    int32_t value;
};

struct input_id {
    uint16_t bustype;
    uint16_t vendor;
    uint16_t product;
    uint16_t version;
};

#define KEY_ESC 1
#define EVIOCGVERSION _IOR('E', 0x01, int)
#define EVIOCGID _IOR('E', 0x02, struct input_id)
#define EVIOCGNAME(len) _IOC(_IOC_READ, 'E', 0x06, len)
#define EVIOCGRAB _IOW('E', 0x90, int)

#define TIMEOUT_MS 30000

static const char *const PATHS[2] = {"/dev/input/event0", "/dev/input/event1"};

static void unprivileged_open(void)
{
    pid_t pid = fork();
    if (pid < 0) {
        printf("inputtest: unprivileged open: fork failed\n");
        return;
    }
    if (pid == 0) {
        if (setgid(1000) != 0 || setuid(1000) != 0) {
            printf("inputtest: unprivileged open: setuid failed\n");
            fflush(stdout);
            _exit(0);
        }
        int fd = open(PATHS[0], O_RDONLY | O_NONBLOCK);
        if (fd < 0 && errno == EACCES)
            printf("inputtest: unprivileged open: EACCES\n");
        else if (fd < 0)
            printf("inputtest: unprivileged open: %s\n", strerror(errno));
        else
            printf("inputtest: unprivileged open: opened (fd %d)\n", fd);
        fflush(stdout);
        _exit(0);
    }
    int status;
    waitpid(pid, &status, 0);
}

static long elapsed_ms(const struct timespec *start)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (now.tv_sec - start->tv_sec) * 1000 + (now.tv_nsec - start->tv_nsec) / 1000000;
}

int main(void)
{
    int fd[2];
    for (int i = 0; i < 2; i++) {
        fd[i] = open(PATHS[i], O_RDONLY | O_NONBLOCK);
        if (fd[i] < 0) {
            printf("inputtest: cannot open %s: %s\n", PATHS[i], strerror(errno));
            return 1;
        }
    }
    for (int i = 0; i < 2; i++) {
        char name[64] = "";
        int version = 0;
        struct input_id id = {0, 0, 0, 0};
        ioctl(fd[i], EVIOCGNAME(sizeof name - 1), name);
        ioctl(fd[i], EVIOCGVERSION, &version);
        ioctl(fd[i], EVIOCGID, &id);
        printf("inputtest: %s name=\"%s\" version=0x%x bus=0x%x vendor=0x%x product=0x%x\n", PATHS[i],
               name, (unsigned)version, id.bustype, id.vendor, id.product);
    }
    fflush(stdout);

    unprivileged_open();

    /* raw mode without echo: the keys pressed during the test must not show on the console */
    struct termios saved, raw;
    int have_termios = tcgetattr(0, &saved) == 0;
    if (have_termios) {
        raw = saved;
        cfmakeraw(&raw);
        tcsetattr(0, TCSANOW, &raw);
    }

    if (ioctl(fd[0], EVIOCGRAB, 1) != 0)
        printf("inputtest: grab: %s\n", strerror(errno));
    printf("inputtest: ready\n");
    fflush(stdout);

    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    int done = 0;
    while (!done) {
        long left = TIMEOUT_MS - elapsed_ms(&start);
        if (left <= 0) {
            if (have_termios)
                tcsetattr(0, TCSANOW, &saved);
            printf("inputtest: timeout\n");
            fflush(stdout);
            return 2;
        }
        struct pollfd pfd[2] = {{fd[0], POLLIN, 0}, {fd[1], POLLIN, 0}};
        if (poll(pfd, 2, (int)left) < 0 && errno != EINTR) {
            int err = errno;
            if (have_termios)
                tcsetattr(0, TCSANOW, &saved);
            printf("inputtest: poll: %s\n", strerror(err));
            fflush(stdout);
            return 3;
        }
        for (int i = 0; i < 2 && !done; i++) {
            if (!(pfd[i].revents & POLLIN))
                continue;
            struct input_event ev;
            while (read(fd[i], &ev, sizeof ev) == (ssize_t)sizeof ev) {
                printf("event %d type=%u code=%u value=%d\n", i, ev.type, ev.code, ev.value);
                fflush(stdout);
                if (i == 0 && ev.type == 1 && ev.code == KEY_ESC && ev.value == 0) {
                    done = 1;
                    break;
                }
            }
        }
    }

    /* every key went to the grabbing reader only: the terminal has nothing to read */
    struct pollfd tty = {0, POLLIN, 0};
    printf("inputtest: tty %s during the grab\n", poll(&tty, 1, 0) > 0 ? "received keys" : "quiet");
    ioctl(fd[0], EVIOCGRAB, 0);
    if (have_termios)
        tcsetattr(0, TCSANOW, &saved);
    tcflush(0, TCIFLUSH);           /* the shell must not run the keys typed meanwhile */
    printf("INPUTTEST_DONE\n");
    fflush(stdout);
    return 0;
}
