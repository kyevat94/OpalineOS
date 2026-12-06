/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/* Linear framebuffer from the bootloader (GOP). Colors are 0xRRGGBB. */
#ifndef OPALINE_FB_H
#define OPALINE_FB_H

#include <opaline/types.h>
#include <boot/bootinfo.h>

struct fb {
    u8 *base;               /* where the console draws: the screen, or its copy while a program has the screen */
    u32 width, height, pitch;
    u8 rs, gs, bs;          /* bit position of red, green and blue */
    u64 phys, size;         /* the screen's physical address and size in bytes (for /dev/fb0) */
};

extern struct fb fb;

bool fb_init(const struct boot_framebuffer *info);
/* A program that owns the screen (E8.3): the console draws into a copy of it, which a program cannot see, until
   the screen comes back. The copy is made once and kept. All three are called with the console lock held.
   fb_shadow_alloc is the one that may fail (no memory); call it before taking the lock. */
bool fb_shadow_alloc(void);
void fb_shadow_enter(void);   /* the copy takes the screen's pixels and receives the drawing */
void fb_shadow_leave(void);   /* the drawing goes to the screen again, which gets the copy */
bool fb_shadowed(void);
void fb_fill(u32 x, u32 y, u32 w, u32 h, u32 rgb);
/* Draws an 8-bit alpha mask in color `fg` over the solid color `bg`. */
void fb_alpha_mask(u32 x, u32 y, u32 w, u32 h, const u8 *alpha, u32 fg, u32 bg);
/* Moves a block of rows up by `dy` pixels (used for scrolling). */
void fb_scroll_up(u32 y, u32 h, u32 dy);
/* Copies a w x h block from (sx, sy) to (dx, dy); the two may overlap. */
void fb_move(u32 dx, u32 dy, u32 sx, u32 sy, u32 w, u32 h);
/* Inverts the colors of a rectangle (doing it twice restores it): the text cursor. */
void fb_invert(u32 x, u32 y, u32 w, u32 h);

#endif
