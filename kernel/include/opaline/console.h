/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * Kernel console: UTF-8 text on the framebuffer and on COM1.
 *
 * kprintf() understands %s %c %d %i %u %x %X %p %%, with the flags '0' and
 * '-', a width, and the length modifiers l, ll and z.
 */
#ifndef OPALINE_CONSOLE_H
#define OPALINE_CONSOLE_H

#include <opaline/types.h>

/* Theme colors (project.md, section 6.1). */
#define COLOR_BACKGROUND  0x0E1424
#define COLOR_TEXT        0xF2F4F8
#define COLOR_SECONDARY   0xA9B3C4
#define COLOR_ACCENT      0xF28B82
#define COLOR_SUCCESS     0x5BD69A
#define COLOR_WARNING     0xF5C451
#define COLOR_ERROR       0xF0606A
#define COLOR_INFO        0x5AA9F7

/* Sets up the screen part of the console. Without a font, only COM1 is used. */
void console_init(const void *font, size_t font_size);
bool console_has_screen(void);
void console_get_size(u32 *cols, u32 *rows);   /* in characters */
void console_get_cursor(u32 *col, u32 *row);   /* where the next character goes */
void console_clear(u32 background);
void console_set_color(u32 fg);
/* Low level: the caller holds the console lock (kprintf and kputs take it themselves). */
void console_write(const char *utf8, size_t n);
u64 console_lock(void);
void console_unlock(u64 flags);
/* Dry run (console lock held): from console_dry_begin() on, console_write only moves the cursor,
   nothing reaches the screen or COM1, so a caller can measure what text will do before writing it
   all at once; console_dry_end() puts the cursor back where console_dry_begin() found it. */
void console_dry_begin(void);
void console_dry_end(void);
/* A program takes the screen (on) or gives it back: the console draws into a copy meanwhile and redraws
   when it comes back (E8.3). owner: the process that took it; console_graphics_owner_gone(pid) is its end.
   0, or -ENOMEM (no memory for the copy). */
int console_set_graphics(bool on, u64 owner);
bool console_graphics(void);
void console_graphics_owner_gone(u64 pid);
/* Starts the thread that blinks the cursor (needs the scheduler). */
void console_start_cursor_blink(void);

int kprintf(const char *fmt, ...) PRINTF(1, 2);
void kputs(const char *s, size_t n);   /* raw text (UTF-8), as one locked write */
int kvprintf(const char *fmt, va_list ap);
int ksnprintf(char *buf, size_t size, const char *fmt, ...) PRINTF(3, 4);

#endif
