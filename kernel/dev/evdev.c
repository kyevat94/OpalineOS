/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * The input core and evdev (stage E8.1): /dev/input/event0 (the keyboard) and event1 (the mouse),
 * as Linux's evdev driver. Each open of a node is a client with its own queue of 256 events:
 * opening the node gives a vnode of its own (the vnode op `open`), freed with the last close.
 * A read takes whole struct input_event (24 bytes), and only complete groups (up to an
 * EV_SYN/SYN_REPORT); a full queue is emptied and starts again with EV_SYN/SYN_DROPPED, so the
 * reader knows it lost events. The nodes are root's, mode 0600, as on Linux.
 *
 * The queues change with interrupts off; user memory is only touched with them on (a bounce
 * buffer for read, as pipe.c), since a user access may fault and the fault handler may sleep.
 */
#include <opaline/errno.h>
#include <opaline/input.h>
#include <opaline/mm.h>
#include <opaline/proc.h>
#include <opaline/sched.h>
#include <opaline/spinlock.h>
#include <opaline/string.h>
#include <opaline/time.h>
#include <opaline/uvm.h>
#include <opaline/vfs.h>

#define EV_VERSION 0x010001
#define EVDEV_QUEUE 256
#define EVDEV_INO 7               /* event0; event1 is 8 (devfs numbers its own files from 1) */

#define CLOCK_REALTIME  0
#define CLOCK_MONOTONIC 1
#define CLOCK_BOOTTIME  7   /* no suspend: the same as monotonic */
#define POLLWRNORM      0x100

/* ioctl numbers: direction (bits 30-31), size (16-29), type (8-15), number (0-7) */
#define IOC_READ  2u
#define IOC_WRITE 1u
#define EVIOC(dir, nr, size) ((dir) << 30 | (u32)(size) << 16 | 'E' << 8 | (nr))
#define EVIOCGVERSION EVIOC(IOC_READ, 0x01, 4)
#define EVIOCGID      EVIOC(IOC_READ, 0x02, 8)
#define EVIOCGRAB     EVIOC(IOC_WRITE, 0x90, 4)
#define EVIOCSCLOCKID EVIOC(IOC_WRITE, 0xa0, 4)
#define EVIOCGKEY_NR  0x18        /* EVIOCGKEY(len) */
#define EVIOCGNAME_NR 0x06        /* EVIOCGNAME(len) */
#define EVIOCGPHYS_NR 0x07        /* EVIOCGPHYS(len), EVIOCGUNIQ(len) 0x08: none here */
#define EVIOCGUNIQ_NR 0x08
#define EVIOCGPROP_NR 0x09        /* EVIOCGPROP(len): INPUT_PROP_CNT bits */
#define EVIOCGLED_NR  0x19        /* EVIOCGLED(len): LED_CNT bits */
#define EVIOCGSND_NR  0x1a        /* EVIOCGSND(len): SND_CNT bits */
#define EVIOCGSW_NR   0x1b        /* EVIOCGSW(len): SW_CNT bits */
#define EVIOCGBIT_NR  0x20        /* EVIOCGBIT(ev, len): 0x20 + ev */

struct input_event {              /* Linux's, on x86-64 */
    i64 tv_sec, tv_usec;
    u16 type, code;
    i32 value;
};

struct evdev_client {
    struct vnode vn;              /* the open file's vnode (priv: this client) */
    struct input_dev *dev;
    struct evdev_client *next;    /* the device's clients */
    u32 head, len;                /* head: the next event to read */
    u32 ready;                    /* of the len events, those a read may take: up to the last SYN_REPORT */
    u32 clock;                    /* CLOCK_REALTIME (the default) or CLOCK_MONOTONIC: the time stamps */
    struct input_event queue[EVDEV_QUEUE];
};

/* every reader of every client waits here (a few readers at most: waking them all is cheap) */
static struct waitqueue readers;

struct input_dev input_keyboard = {
    .name = "AT Translated Set 2 keyboard",
    .id = {BUS_I8042, 0x0001, 0x0001, 0xab41},   /* version: Linux's atkbd */
    .evbit = {1u << EV_SYN | 1u << EV_KEY},
    .keybit = {~1ull, ~0ull},                     /* KEY_ESC (1) to 127 */
};

struct input_dev input_mouse = {
    .name = "ImPS/2 Generic Wheel Mouse",
    .id = {BUS_I8042, 0x0002, 0x0002, 0x0003},   /* version: Linux's psmouse model, PSMOUSE_IMPS */
    .evbit = {1u << EV_SYN | 1u << EV_KEY | 1u << EV_REL},
    .keybit = {[BTN_LEFT / 64] = 7ull << (BTN_LEFT % 64)},   /* BTN_LEFT, BTN_RIGHT, BTN_MIDDLE */
    .relbit = {1u << REL_X | 1u << REL_Y | 1u << REL_WHEEL},
};

/* Appends an event to a client's queue (interrupts off). */
static void client_push(struct evdev_client *c, u16 type, u16 code, i32 value, u64 ns) {
    struct input_event ev = {(i64)(ns / NS_PER_SEC), (i64)(ns % NS_PER_SEC / 1000), type, code, value};
    if (c->len == EVDEV_QUEUE) {   /* full: everything goes; readable again at the next SYN_REPORT */
        c->queue[c->head] = (struct input_event){ev.tv_sec, ev.tv_usec, EV_SYN, SYN_DROPPED, 0};
        c->len = 1;
        c->ready = 0;
    }
    c->queue[(c->head + c->len) % EVDEV_QUEUE] = ev;
    c->len++;
    if (type == EV_SYN && code == SYN_REPORT) c->ready = c->len;
}

void input_report(struct input_dev *dev, u16 type, u16 code, i32 value) {
    u64 now[2] = {time_realtime_ns(), time_monotonic_ns()};   /* by the client's clock */
    bool report = type == EV_SYN && code == SYN_REPORT;
    u64 f = irq_save();
    if (type == EV_KEY && code <= KEY_MAX) {   /* 0 released; 1 pressed, 2 repeated: down */
        if (value) dev->key[code / 64] |= 1ull << (code % 64);
        else dev->key[code / 64] &= ~(1ull << (code % 64));
    }
    for (struct evdev_client *c = dev->grab ? dev->grab : dev->clients; c; c = dev->grab ? NULL : c->next)
        client_push(c, type, code, value, now[c->clock]);
    irq_restore(f);
    if (report) {
        waitqueue_wake_all(&readers);
        vfs_poll_notify();
    }
}

/* ---- the open file ------------------------------------------------------------------------ */

static i64 evdev_read(struct vnode *v, u64 off, void *out, u64 count) {
    (void)off;
    struct evdev_client *c = v->priv;
    bool nonblock = thread_current()->io_nonblock;
    if (count == 0) return nonblock && !__atomic_load_n(&c->ready, __ATOMIC_ACQUIRE) ? -EAGAIN : 0;   /* as Linux */
    if (count < sizeof(struct input_event)) return -EINVAL;
    u64 max = count / sizeof(struct input_event);
    /* the bounce buffer is the size of what there is to take, allocated once events came (as pipe.c's
       ring_read); another reader of the same open file may take them meanwhile: then this one waits again */
    struct input_event *bounce = NULL;
    u64 bsize = 0, got;
    for (;;) {
        u64 f = irq_save();
        i64 err = 0;
        while (!c->ready && !err) {
            if (nonblock) err = -EAGAIN;
            else if (waitqueue_wait_intr(&readers) < 0) err = -EINTR;   /* a signal arrived */
        }
        if (err || bsize) {
            got = err ? 0 : MIN(bsize, (u64)c->ready);
            for (u64 i = 0; i < got; i++) bounce[i] = c->queue[(c->head + i) % EVDEV_QUEUE];
            c->head = (u32)((c->head + got) % EVDEV_QUEUE);
            c->len -= (u32)got;
            c->ready -= (u32)got;
            irq_restore(f);
            if (err) {
                kfree(bounce);
                return err;
            }
            break;
        }
        u64 want = MIN(max, (u64)c->ready);   /* events, no buffer yet */
        irq_restore(f);
        bounce = kmalloc(want * sizeof *bounce);
        if (!bounce) return -ENOMEM;
        bsize = want;
    }
    memcpy(out, bounce, got * sizeof *bounce);
    kfree(bounce);
    return (i64)(got * sizeof *bounce);
}

static i64 evdev_write(struct vnode *v, u64 off, const void *in, u64 len) {
    (void)v, (void)off, (void)in, (void)len;
    return -EINVAL;   /* injecting events (Linux allows it to root) is not supported */
}

static u32 evdev_poll(struct vnode *v, u32 flags) {
    (void)flags;
    struct evdev_client *c = v->priv;
    u32 ev = POLLOUT | POLLWRNORM;   /* always writable, as Linux's evdev */
    if (__atomic_load_n(&c->ready, __ATOMIC_ACQUIRE)) ev |= POLLIN | POLLRDNORM;
    return ev;
}

/* Copies len bytes to the caller's memory at arg (interrupts on, no lock held): len, or -EFAULT. */
static int copy_out(u64 arg, const void *src, u64 len) {
    if (len == 0) return 0;
    if (!mm_user_access(thread_current()->process->mm, arg, len, true)) return -EFAULT;
    memcpy((void *)arg, src, len);
    return (int)len;
}

/* EVIOCGBIT(ev, size): the capability bitmap of event type ev (0: the types), as many bytes as
   Linux's for that type (its *_MAX bits, in whole longs), cut to size. */
static int get_bits(struct input_dev *dev, u32 ev, u32 size, u64 arg) {
    static const u64 none[2];
    const u64 *bits = none;
    u32 max;
    switch (ev) {
    case 0:      bits = dev->evbit; max = EV_MAX; break;
    case EV_KEY: bits = dev->keybit; max = KEY_MAX; break;
    case EV_REL: bits = dev->relbit; max = REL_MAX; break;
    case 0x03:   max = 0x3f; break;   /* EV_ABS: ABS_MAX */
    case 0x04:   max = 0x07; break;   /* EV_MSC */
    case 0x05:   max = 0x10; break;   /* EV_SW */
    case 0x11:   max = 0x0f; break;   /* EV_LED */
    case 0x12:   max = 0x07; break;   /* EV_SND */
    case 0x15:   max = 0x7f; break;   /* EV_FF */
    default:     return -EINVAL;
    }
    return copy_out(arg, bits, MIN((u64)size, (max + 63) / 64 * 8));
}

static int evdev_ioctl(struct vnode *v, u64 request, u64 arg) {
    struct evdev_client *c = v->priv;
    struct input_dev *dev = c->dev;
    u32 cmd = (u32)request;   /* an unsigned int in Linux */
    int r = 0;
    switch (cmd) {
    case EVIOCGVERSION: {
        int version = EV_VERSION;
        return copy_out(arg, &version, sizeof version) < 0 ? -EFAULT : 0;
    }
    case EVIOCGID:
        return copy_out(arg, &dev->id, sizeof dev->id) < 0 ? -EFAULT : 0;
    case EVIOCGRAB: {   /* the argument is the value itself: nonzero grabs, 0 lets go */
        u64 f = irq_save();
        if (arg) {
            if (dev->grab) r = -EBUSY;   /* this client's own grab too, as Linux */
            else dev->grab = c;
        } else {
            if (dev->grab != c) r = -EINVAL;
            else dev->grab = NULL;
        }
        irq_restore(f);
        return r;
    }
    case EVIOCSCLOCKID: {
        if (!mm_user_access(thread_current()->process->mm, arg, 4, false)) return -EFAULT;
        int id;
        memcpy(&id, (const void *)arg, sizeof id);
        if (id != CLOCK_REALTIME && id != CLOCK_MONOTONIC && id != CLOCK_BOOTTIME) return -EINVAL;
        if (id == CLOCK_BOOTTIME) id = CLOCK_MONOTONIC;
        u64 ns = id == CLOCK_REALTIME ? time_realtime_ns() : time_monotonic_ns();
        u64 f = irq_save();
        bool flushed = c->clock != (u32)id && c->len;
        if (flushed) {   /* events stamped by the old clock go (as Linux): the reader sees SYN_DROPPED */
            c->len = 0;
            client_push(c, EV_SYN, SYN_DROPPED, 0, ns);
            c->ready = c->len;
        }
        c->clock = (u32)id;
        irq_restore(f);
        if (flushed) {
            waitqueue_wake_all(&readers);
            vfs_poll_notify();
        }
        return 0;
    }
    }
    /* the ones with a length: the bytes copied */
    if ((cmd >> 8 & 0xff) != 'E' || cmd >> 30 != IOC_READ) return -ENOTTY;
    u32 nr = cmd & 0xff, size = cmd >> 16 & 0x3fff;
    if (nr == EVIOCGNAME_NR) return copy_out(arg, dev->name, MIN((u64)size, strlen(dev->name) + 1));
    if (nr == EVIOCGKEY_NR) {
        u64 key[ARRAY_SIZE(dev->key)];
        u64 f = irq_save();
        memcpy(key, dev->key, sizeof key);
        irq_restore(f);
        return copy_out(arg, key, MIN((u64)size, sizeof key));
    }
    if (nr == EVIOCGPHYS_NR || nr == EVIOCGUNIQ_NR) return -ENOENT;   /* no such string */
    /* bitmaps of state this device has none of: zeros, Linux's length (CNT bits in whole bytes) */
    static const u8 zeros[4];
    if (nr == EVIOCGPROP_NR) return copy_out(arg, zeros, MIN((u64)size, 4));   /* 0x20 bits */
    if (nr == EVIOCGLED_NR) return copy_out(arg, zeros, MIN((u64)size, 2));    /* 0x10 */
    if (nr == EVIOCGSND_NR) return copy_out(arg, zeros, MIN((u64)size, 1));    /* 0x08 */
    if (nr == EVIOCGSW_NR) return copy_out(arg, zeros, MIN((u64)size, 3));     /* 0x11 */
    if ((nr & ~(u32)EV_MAX) == EVIOCGBIT_NR) return get_bits(dev, nr & EV_MAX, size, arg);
    return -ENOTTY;
}

/* root's, mode 0600 (only root reads input devices, as on Linux); rdev: Linux's (13, 64 + N) */
static int evdev_stat(struct vnode *v, struct vnode_stat *st) {
    memset(st, 0, sizeof *st);
    st->ino = v->ino;
    st->mode = 0x2000 | 0600;   /* S_IFCHR */
    st->links = 1;
    st->dev = 2;
    st->rdev = 13 << 8 | (64 + v->ino - EVDEV_INO);
    return 0;
}

/* the last close: a grab ends, and the client leaves its device */
static void evdev_release(struct vnode *v) {
    struct evdev_client *c = v->priv;
    struct input_dev *dev = c->dev;
    u64 f = irq_save();
    if (dev->grab == c) dev->grab = NULL;
    for (struct evdev_client **pp = &dev->clients; *pp; pp = &(*pp)->next)
        if (*pp == c) {
            *pp = c->next;
            break;
        }
    irq_restore(f);
    kfree(c);
}

static const struct vnode_ops client_ops = {
    .read = evdev_read, .write = evdev_write, .ioctl = evdev_ioctl, .stat = evdev_stat, .poll = evdev_poll,
    .release = evdev_release};

/* ---- the device nodes --------------------------------------------------------------------- */

/* open(): a new client, with a vnode of its own */
static int evdev_open(struct vnode *node, u32 flags, struct vnode **out) {
    (void)flags;
    struct evdev_client *c = kcalloc(1, sizeof *c);
    if (!c) return -ENOMEM;
    c->dev = node->priv;
    c->vn.type = VN_CHARDEV;
    c->vn.refs = 1;   /* the open file's */
    c->vn.ino = node->ino;
    c->vn.ops = &client_ops;
    c->vn.priv = c;
    u64 f = irq_save();
    c->next = c->dev->clients;
    c->dev->clients = c;
    irq_restore(f);
    *out = &c->vn;
    return 0;
}

static const struct vnode_ops node_ops = {.open = evdev_open, .stat = evdev_stat};

static struct vnode nodes[] = {
    {.type = VN_CHARDEV, .refs = 1, .ino = EVDEV_INO, .ops = &node_ops, .priv = &input_keyboard},
    {.type = VN_CHARDEV, .refs = 1, .ino = EVDEV_INO + 1, .ops = &node_ops, .priv = &input_mouse},
};

struct vnode *evdev_node(u32 index) { return index < ARRAY_SIZE(nodes) ? &nodes[index] : NULL; }
