/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * /dev/fb0 (stage E8.3): the screen as Linux's fbdev shows it, for the compositor of E8.6 and any program that
 * paints the screen. The nodes's mode is 0600, root's, as on Linux (and as the evdev nodes).
 *
 * ioctl: FBIOGET_VSCREENINFO and FBIOGET_FSCREENINFO (the mode, as struct fb_var_screeninfo and
 * fb_fix_screeninfo of Linux's x86-64), FBIOPUT_VSCREENINFO and FBIOPAN_DISPLAY (only what already is: the
 * mode cannot change and there is no second page), FBIOBLANK (unblank only).
 * mmap: the whole screen memory, MAP_SHARED, write-combining (the PAT entry the kernel's own mapping of it
 * uses). Its pages are device memory (a memory object with a physical address, kernel/mm/uvm.c): they have no
 * reference count and every mapping of them is gone with its process.
 * There is no read or write: a program maps it (the node has no file offset to seek in).
 *
 * The program must own the screen first (KDSETMODE KD_GRAPHICS on the terminal, kernel/console.c), or the
 * console draws over what it paints; mapping does not take it by itself, as on Linux.
 */
#include <opaline/errno.h>
#include <opaline/fb.h>
#include <opaline/mm.h>
#include <opaline/proc.h>
#include <opaline/string.h>
#include <opaline/uvm.h>
#include <opaline/vfs.h>

#define FBIOGET_VSCREENINFO 0x4600
#define FBIOPUT_VSCREENINFO 0x4601
#define FBIOGET_FSCREENINFO 0x4602
#define FBIOPAN_DISPLAY     0x4606
#define FBIOBLANK           0x4611
#define FB_TYPE_PACKED_PIXELS 0
#define FB_VISUAL_TRUECOLOR   2
#define FB_ACTIVATE_NOW       0
#define FB_VMODE_NONINTERLACED 0
#define FBDEV_INO 9

struct fb_bitfield {
    u32 offset, length, msb_right;
};

struct fb_var_screeninfo {   /* Linux's, 160 bytes */
    u32 xres, yres, xres_virtual, yres_virtual, xoffset, yoffset, bits_per_pixel, grayscale;
    struct fb_bitfield red, green, blue, transp;
    u32 nonstd, activate, height, width, accel_flags;
    u32 pixclock, left_margin, right_margin, upper_margin, lower_margin, hsync_len, vsync_len, sync, vmode, rotate,
        colorspace;
    u32 reserved[4];
};

struct fb_fix_screeninfo {   /* Linux's on x86-64, 80 bytes */
    char id[16];
    u64 smem_start;
    u32 smem_len, type, type_aux, visual;
    u16 xpanstep, ypanstep, ywrapstep;
    u32 line_length;
    u64 mmio_start;
    u32 mmio_len, accel;
    u16 capabilities, reserved[2];
};

_Static_assert(sizeof(struct fb_var_screeninfo) == 160, "fb_var_screeninfo");
_Static_assert(sizeof(struct fb_fix_screeninfo) == 80, "fb_fix_screeninfo");

static struct memobj *screen_obj;   /* the memory a mapping shows; one reference held for good */

static void var_info(struct fb_var_screeninfo *v) {
    memset(v, 0, sizeof *v);
    v->xres = v->xres_virtual = fb.width;
    v->yres = v->yres_virtual = fb.height;
    v->bits_per_pixel = 32;
    v->red = (struct fb_bitfield){fb.rs, 8, 0};
    v->green = (struct fb_bitfield){fb.gs, 8, 0};
    v->blue = (struct fb_bitfield){fb.bs, 8, 0};
    v->activate = FB_ACTIVATE_NOW;
    v->height = v->width = 0xFFFFFFFFu;   /* the size in millimeters is not known */
    v->vmode = FB_VMODE_NONINTERLACED;
}

static void fix_info(struct fb_fix_screeninfo *f) {
    memset(f, 0, sizeof *f);
    memcpy(f->id, "OpalineFB", 10);
    f->smem_start = fb.phys;
    f->smem_len = (u32)screen_obj->size;
    f->type = FB_TYPE_PACKED_PIXELS;
    f->visual = FB_VISUAL_TRUECOLOR;
    f->line_length = fb.pitch;
}

/* Copies to the caller's memory (interrupts on, no lock held): 0, or -EFAULT. */
static int copy_out(u64 arg, const void *src, u64 len) {
    if (!mm_user_access(thread_current()->process->mm, arg, len, true)) return -EFAULT;
    memcpy((void *)arg, src, len);
    return 0;
}

static int fbdev_ioctl(struct vnode *v, u64 request, u64 arg) {
    (void)v;
    struct fb_var_screeninfo var;
    switch ((u32)request) {
    case FBIOGET_VSCREENINFO:
        var_info(&var);
        return copy_out(arg, &var, sizeof var);
    case FBIOGET_FSCREENINFO: {
        struct fb_fix_screeninfo fix;
        fix_info(&fix);
        return copy_out(arg, &fix, sizeof fix);
    }
    case FBIOPUT_VSCREENINFO:
    case FBIOPAN_DISPLAY: {   /* what already is is accepted; anything else is not possible */
        struct fb_var_screeninfo want, have;
        if (!mm_user_access(thread_current()->process->mm, arg, sizeof want, false)) return -EFAULT;
        memcpy(&want, (const void *)arg, sizeof want);
        var_info(&have);
        bool same = want.xres == have.xres && want.yres == have.yres && want.bits_per_pixel == have.bits_per_pixel &&
                    want.xoffset == 0 && want.yoffset == 0 && want.xres_virtual <= have.xres_virtual &&
                    want.yres_virtual <= have.yres_virtual;
        if (!same) return -EINVAL;
        if ((u32)request == FBIOPUT_VSCREENINFO) return copy_out(arg, &have, sizeof have);   /* as Linux: what was set */
        return 0;
    }
    case FBIOBLANK:   /* the value itself: FB_BLANK_UNBLANK (0) only */
        return arg == 0 ? 0 : -EINVAL;
    default:
        return -ENOTTY;
    }
}

static int fbdev_mmap(struct vnode *v, u64 offset, u64 len, bool shared, struct memobj **out) {
    (void)v;
    if (!shared) return -ENODEV;
    if (offset > screen_obj->size || len > screen_obj->size - offset) return -EINVAL;   /* as Linux: past smem_len */
    memobj_ref(screen_obj);
    *out = screen_obj;
    return 0;
}

static int fbdev_stat(struct vnode *v, struct vnode_stat *st) {
    memset(st, 0, sizeof *st);
    st->ino = v->ino;
    st->mode = 0x2000 | 0600;   /* S_IFCHR; root's, as Linux */
    st->links = 1;
    st->dev = 2;
    st->rdev = 29 << 8;         /* Linux's (29, 0) */
    return 0;
}

static const struct vnode_ops fbdev_ops = {.ioctl = fbdev_ioctl, .stat = fbdev_stat, .mmap = fbdev_mmap};
static struct vnode fbdev_vnode = {.type = VN_CHARDEV, .refs = 1, .ino = FBDEV_INO, .ops = &fbdev_ops};

/* The node, or NULL if there is no screen to show (no framebuffer, or not page aligned). */
struct vnode *fbdev_node(void) {
    if (!screen_obj) {
        u64 bytes = MAX(fb.size, (u64)fb.pitch * fb.height);
        if (!fb.base || !fb.phys || fb.phys % PAGE_SIZE || !bytes) return NULL;
        screen_obj = memobj_new_device(fb.phys, ALIGN_UP(bytes, PAGE_SIZE));
    }
    return screen_obj ? &fbdev_vnode : NULL;
}
