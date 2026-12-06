/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
#include <opaline/fb.h>
#include <opaline/mm.h>
#include <opaline/string.h>

struct fb fb;
static u8 *hw_base;   /* the screen itself, which fb.base is while no program owns it */
static u8 *shadow;    /* the copy the console draws into meanwhile */

bool fb_init(const struct boot_framebuffer *info) {
    if (!info->base || info->bpp != 32) return false;
    fb.base = (u8 *)info->base;
    fb.width = info->width;
    fb.height = info->height;
    fb.pitch = info->pitch;
    fb.rs = info->red_shift;
    fb.gs = info->green_shift;
    fb.bs = info->blue_shift;
    fb.phys = info->base_phys;
    fb.size = info->size;
    hw_base = fb.base;
    return true;
}

static u64 screen_bytes(void) { return (u64)fb.pitch * fb.height; }

bool fb_shadow_alloc(void) {
    if (!hw_base) return false;
    if (__atomic_load_n(&shadow, __ATOMIC_ACQUIRE)) return true;
    u64 pages = ALIGN_UP(screen_bytes(), PAGE_SIZE) / PAGE_SIZE;
    u64 phys = pmm_alloc_pages(pages);
    if (!phys) return false;
    u8 *mem = phys_to_virt(phys), *none = NULL;
    if (!__atomic_compare_exchange_n(&shadow, &none, mem, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        pmm_free_pages(phys, pages);   /* another caller was first */
    return true;
}

void fb_shadow_enter(void) {
    if (!shadow || fb.base == shadow) return;
    memcpy(shadow, hw_base, screen_bytes());
    fb.base = shadow;
}

void fb_shadow_leave(void) {
    if (fb.base != shadow) return;
    fb.base = hw_base;
    memcpy(hw_base, shadow, screen_bytes());
}

bool fb_shadowed(void) { return shadow && fb.base == shadow; }

static inline u32 native(u32 rgb) {
    return (((rgb >> 16) & 0xFF) << fb.rs) | (((rgb >> 8) & 0xFF) << fb.gs) | ((rgb & 0xFF) << fb.bs);
}

void fb_fill(u32 x, u32 y, u32 w, u32 h, u32 rgb) {
    if (!fb.base || x >= fb.width || y >= fb.height) return;
    w = MIN(w, fb.width - x);
    h = MIN(h, fb.height - y);
    u32 px = native(rgb);
    for (u32 row = 0; row < h; row++) {
        u32 *p = (u32 *)(fb.base + (u64)(y + row) * fb.pitch) + x;
        for (u32 i = 0; i < w; i++) p[i] = px;
    }
}

void fb_alpha_mask(u32 x, u32 y, u32 w, u32 h, const u8 *alpha, u32 fg, u32 bg) {
    if (!fb.base || x + w > fb.width || y + h > fb.height) return;
    i32 fr = (fg >> 16) & 0xFF, fgc = (fg >> 8) & 0xFF, fbl = fg & 0xFF;
    i32 br = (bg >> 16) & 0xFF, bgc = (bg >> 8) & 0xFF, bbl = bg & 0xFF;
    for (u32 row = 0; row < h; row++) {
        u32 *p = (u32 *)(fb.base + (u64)(y + row) * fb.pitch) + x;
        for (u32 i = 0; i < w; i++) {
            i32 a = *alpha++;
            u32 r = (u32)(br + (fr - br) * a / 255);
            u32 g = (u32)(bgc + (fgc - bgc) * a / 255);
            u32 b = (u32)(bbl + (fbl - bbl) * a / 255);
            p[i] = native(r << 16 | g << 8 | b);
        }
    }
}

void fb_scroll_up(u32 y, u32 h, u32 dy) {
    if (!fb.base || dy >= h) return;
    memmove(fb.base + (u64)y * fb.pitch, fb.base + (u64)(y + dy) * fb.pitch, (u64)(h - dy) * fb.pitch);
}

void fb_move(u32 dx, u32 dy, u32 sx, u32 sy, u32 w, u32 h) {
    if (!fb.base || MAX(dx, sx) + w > fb.width || MAX(dy, sy) + h > fb.height) return;
    for (u32 i = 0; i < h; i++) {
        u32 row = dy > sy ? h - 1 - i : i;   /* overlapping blocks: copy away from the destination */
        memmove(fb.base + (u64)(dy + row) * fb.pitch + (u64)dx * 4, fb.base + (u64)(sy + row) * fb.pitch + (u64)sx * 4,
                (u64)w * 4);
    }
}

void fb_invert(u32 x, u32 y, u32 w, u32 h) {
    if (!fb.base || x >= fb.width || y >= fb.height) return;
    w = MIN(w, fb.width - x);
    h = MIN(h, fb.height - y);
    for (u32 row = 0; row < h; row++) {
        u32 *p = (u32 *)(fb.base + (u64)(y + row) * fb.pitch) + x;
        for (u32 i = 0; i < w; i++) p[i] ^= 0x00FFFFFF;
    }
}
