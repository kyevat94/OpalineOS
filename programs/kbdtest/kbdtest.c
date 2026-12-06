/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * kbdtest: shows what the terminal hands a program for the keys typed (stage E8.2, tools/vm.py's
 * `layouts` test). It reads lines the way any program does (canonical mode, so the line editor's
 * Backspace, arrows and Delete work) and prints each as the bytes it got:
 *
 *     kbdtest: 17 bytes: 61 c3 a7 c3 a3 6f 2c 20 c3 bc 62 65 72 2c 20 c3 b1
 *
 * A line that is only "q" ends it ("kbdtest: done"); so does end of file.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(void)
{
    printf("kbdtest: ready\n");
    fflush(stdout);
    char line[512];
    for (;;) {
        ssize_t n = read(0, line, sizeof line);
        if (n <= 0)
            break;
        size_t len = (size_t)n;
        if (line[len - 1] == '\n')
            len--;
        if (len == 1 && line[0] == 'q')
            break;
        char text[3 * sizeof line + 64];
        int at = snprintf(text, sizeof text, "kbdtest: %zu bytes:", len);
        for (size_t i = 0; i < len; i++)
            at += snprintf(text + at, sizeof text - (size_t)at, " %02x", (unsigned char)line[i]);
        printf("%s\n", text);
        fflush(stdout);
    }
    printf("kbdtest: done\n");
    return 0;
}
