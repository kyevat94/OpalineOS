/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * env: runs a program in a changed environment (installed as /system/bin/env; /usr/bin/env is a
 * link to it, for "#!/usr/bin/env python3" scripts).
 *
 *   env [-i] [-u NAME]... [NAME=VALUE]... [PROGRAM [ARG]...]
 *
 * -i starts from an empty environment, -u removes NAME, NAME=VALUE sets it. Without PROGRAM the
 * environment is printed. As POSIX says, the exit code is 127 if PROGRAM was not found and 126 if
 * it could not be run.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern char **environ;

int main(int argc, char **argv) {
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "--")) {
            i++;
            break;
        }
        if (!strcmp(argv[i], "-i") || !strcmp(argv[i], "-")) {
            clearenv();
        } else if (!strcmp(argv[i], "-u") && i + 1 < argc) {
            unsetenv(argv[++i]);
        } else {
            fprintf(stderr, "env: unknown option %s\n", argv[i]);
            return 125;
        }
    }
    for (; i < argc && strchr(argv[i], '='); i++)
        if (putenv(argv[i]) != 0) {
            perror("env");
            return 125;
        }
    if (i == argc) {
        for (char **e = environ; e && *e; e++) puts(*e);
        return 0;
    }
    execvp(argv[i], argv + i);
    int code = errno == ENOENT ? 127 : 126;
    fprintf(stderr, "env: %s: %s\n", argv[i], strerror(errno));
    return code;
}
