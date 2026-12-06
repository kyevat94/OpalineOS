/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * The input core (kernel/dev/evdev.c): input devices and their evdev nodes, /dev/input/event<N>, with
 * Linux's interface (struct input_event, the EVIOC* ioctls). A driver reports what happened with
 * input_report, one event at a time, and ends each group of events with EV_SYN/SYN_REPORT; readers
 * see a group only once it is complete.
 */
#ifndef OPALINE_INPUT_H
#define OPALINE_INPUT_H

#include <opaline/types.h>

/* event types and codes (linux/input-event-codes.h) */
#define EV_SYN 0x00
#define EV_KEY 0x01
#define EV_REL 0x02
#define EV_MAX 0x1f

#define SYN_REPORT  0
#define SYN_DROPPED 3

#define KEY_MAX    0x2ff
#define BTN_LEFT   0x110
#define BTN_RIGHT  0x111
#define BTN_MIDDLE 0x112

#define REL_X     0x00
#define REL_Y     0x01
#define REL_WHEEL 0x08
#define REL_MAX   0x0f

#define BUS_I8042 0x11

struct input_id {
    u16 bustype, vendor, product, version;
};

struct evdev_client;

struct input_dev {
    const char *name;
    struct input_id id;
    u64 evbit[1];                       /* the event types it reports (bit EV_*) */
    u64 keybit[(KEY_MAX + 64) / 64];    /* the keys and buttons it has */
    u64 relbit[1];                      /* the relative axes it has */
    u64 key[(KEY_MAX + 64) / 64];       /* the keys and buttons down now */
    struct evdev_client *clients;       /* every open file of its node */
    struct evdev_client *grab;          /* EVIOCGRAB: only this client gets the events */
};

/* /dev/input/event0 and event1 */
extern struct input_dev input_keyboard, input_mouse;

/* Reports one event to every reader of `dev` (or only to the one that grabbed it). Only from a
   thread, never from an interrupt handler. */
void input_report(struct input_dev *dev, u16 type, u16 code, i32 value);

/* The device node /dev/input/event<index> (devfs), or NULL past the last one. */
struct vnode *evdev_node(u32 index);

#endif
