/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * fbtest: takes the screen through /dev/fb0 and paints it (stage E8.3).
 *
 *   fbtest clear   clears the text screen and homes the cursor (the test starts from an empty screen)
 *   fbtest info    prints the mode (FBIOGET_VSCREENINFO / FBIOGET_FSCREENINFO) and exits
 *   fbtest paint   takes the screen (KDSETMODE KD_GRAPHICS), maps /dev/fb0, paints the test picture,
 *                  prints "FBTEST_PAINTED" and waits for a line on the terminal; then gives the screen
 *                  back (KD_TEXT) and exits
 *   fbtest leak    as paint, but exits without KD_TEXT: the kernel must give the screen back
 *   fbtest hold    as paint, but never ends: it is killed (Ctrl+C) with the screen taken
 *
 * The picture: the whole screen in 0x123456, and four 64 x 64 squares 32 pixels from the corners: red (top
 * left), green (top right), blue (bottom left) and white (bottom right). tools/vm.py checks those pixels in
 * the QEMU screen dump. While it owns the screen the program prints one line, which the console keeps and
 * shows when the screen is back.
 * Exit codes: 0 done, 1 usage, 2 /dev/fb0 or the terminal failed.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define KDSETMODE 0x4B3A
#define KDGETMODE 0x4B3B
#define KD_TEXT 0
#define KD_GRAPHICS 1
#define FBIOGET_VSCREENINFO 0x4600
#define FBIOGET_FSCREENINFO 0x4602

struct fb_bitfield {
    uint32_t offset, length, msb_right;
};

struct fb_var_screeninfo {
    uint32_t xres, yres, xres_virtual, yres_virtual, xoffset, yoffset, bits_per_pixel, grayscale;
    struct fb_bitfield red, green, blue, transp;
    uint32_t rest[19];
};

struct fb_fix_screeninfo {
    char id[16];
    uint64_t smem_start;
    uint32_t smem_len, type, type_aux, visual;
    uint16_t xpanstep, ypanstep, ywrapstep;
    uint32_t line_length;
    uint64_t mmio_start;
    uint32_t mmio_len, accel;
    uint16_t capabilities, reserved[2];
};

static uint32_t pixel(const struct fb_var_screeninfo *v, uint32_t rgb)
{
    return (((rgb >> 16) & 0xFF) << v->red.offset) | (((rgb >> 8) & 0xFF) << v->green.offset) |
           ((rgb & 0xFF) << v->blue.offset);
}

static void rect(uint8_t *fb, const struct fb_fix_screeninfo *fix, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                 uint32_t px)
{
    for (uint32_t r = 0; r < h; r++) {
        uint32_t *row = (uint32_t *)(fb + (size_t)(y + r) * fix->line_length) + x;
        for (uint32_t c = 0; c < w; c++) row[c] = px;
    }
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "";
    if (!strcmp(mode, "clear")) {
        printf("[H[2J");
        return 0;
    }
    int info = !strcmp(mode, "info");
    if (!info && strcmp(mode, "paint") && strcmp(mode, "leak") && strcmp(mode, "hold")) {
        fprintf(stderr, "usage: fbtest info|paint|leak|hold\n");
        return 1;
    }
    int fd = open("/dev/fb0", O_RDWR);
    if (fd < 0) {
        perror("fbtest: /dev/fb0");
        return 2;
    }
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;
    if (ioctl(fd, FBIOGET_VSCREENINFO, &var) < 0 || ioctl(fd, FBIOGET_FSCREENINFO, &fix) < 0) {
        perror("fbtest: FBIOGET");
        return 2;
    }
    printf("fbtest: %ux%u bpp=%u pitch=%u red=%u green=%u blue=%u smem_len=%u id=%s\n", var.xres, var.yres,
           var.bits_per_pixel, fix.line_length, var.red.offset, var.green.offset, var.blue.offset, fix.smem_len,
           fix.id);
    if (info) return 0;

    int tty = open("/dev/console", O_RDWR);
    if (tty < 0) {
        perror("fbtest: /dev/console");
        return 2;
    }
    uint8_t *fb = mmap(NULL, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (fb == MAP_FAILED) {
        perror("fbtest: mmap");
        return 2;
    }
    if (ioctl(tty, KDSETMODE, KD_GRAPHICS) < 0) {
        perror("fbtest: KDSETMODE");
        return 2;
    }
    printf("fbtest: this line is written while the program owns the screen\n");
    fflush(stdout);
    rect(fb, &fix, 0, 0, var.xres, var.yres, pixel(&var, 0x123456));
    rect(fb, &fix, 32, 32, 64, 64, pixel(&var, 0xFF0000));
    rect(fb, &fix, var.xres - 96, 32, 64, 64, pixel(&var, 0x00FF00));
    rect(fb, &fix, 32, var.yres - 96, 64, 64, pixel(&var, 0x0000FF));
    rect(fb, &fix, var.xres - 96, var.yres - 96, 64, 64, pixel(&var, 0xFFFFFF));
    printf("FBTEST_PAINTED\n");
    fflush(stdout);
    if (!strcmp(mode, "hold")) {
        for (;;) pause();
    }
    char line[64];
    if (!fgets(line, sizeof line, stdin)) line[0] = 0;
    if (!strcmp(mode, "paint") && ioctl(tty, KDSETMODE, KD_TEXT) < 0) {
        perror("fbtest: KDSETMODE");
        return 2;
    }
    printf("FBTEST_DONE %s\n", mode);
    return 0;
}
