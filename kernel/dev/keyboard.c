/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * PS/2 keyboard: the i8042 controller, scan code set 1 (the controller translates), by interrupt.
 *
 * The IRQ 1 handler only moves the controller's bytes into a ring and wakes the keyboard thread;
 * the thread decodes them into Linux key codes, reports them on /dev/input/event0 (evdev) and
 * turns them into UTF-8 text for the terminal (US layout). The thread also drains the controller
 * itself every 10 ms, so a lost interrupt, or a machine where IRQ 1 cannot be routed, still has a
 * keyboard. Every wait on the controller is bounded: without an i8042 (port 0x64 reads 0xFF) the
 * boot goes on without a keyboard. More layouts come later in E8, USB keyboards in E13.
 */
#include <opaline/arch/apic.h>
#include <opaline/arch/cpu.h>
#include <opaline/arch/idt.h>
#include <opaline/arch/ioapic.h>
#include <opaline/console.h>
#include <opaline/input.h>
#include <opaline/sched.h>
#include <opaline/serial.h>
#include <opaline/spinlock.h>
#include <opaline/vfs.h>

#define PS2_DATA    0x60
#define PS2_STATUS  0x64   /* read: status; write: a controller command */
#define STATUS_OUTPUT_FULL 0x01
#define STATUS_INPUT_FULL  0x02
#define STATUS_FROM_MOUSE  0x20

#define CMD_READ_CONFIG   0x20
#define CMD_WRITE_CONFIG  0x60
#define CMD_DISABLE_KBD   0xAD
#define CONFIG_KBD_IRQ       0x01
#define CONFIG_KBD_DISABLED  0x10
#define CONFIG_TRANSLATE     0x40

#define CONTROLLER_TIMEOUT_MS 50   /* a controller answers in microseconds; this is for none at all */
#define DRAIN_MAX  32              /* bytes read in one go (the controller holds 16 at most) */
#define POLL_MS    10              /* the fallback: the thread drains the controller this often */

/* ---- the controller ------------------------------------------------------------------------ */

static bool wait_input_empty(void) {
    u64 start = time_ms();
    while (inb(PS2_STATUS) & STATUS_INPUT_FULL)
        if (time_ms() - start >= CONTROLLER_TIMEOUT_MS) return false;
    return true;
}

static bool send_command(u8 cmd) {
    if (!wait_input_empty()) return false;
    outb(PS2_STATUS, cmd);
    return true;
}

static bool send_data(u8 data) {
    if (!wait_input_empty()) return false;
    outb(PS2_DATA, data);
    return true;
}

/* The controller's answer to a command; a byte from the mouse meanwhile is dropped. */
static bool read_answer(u8 *out) {
    u64 start = time_ms();
    while (time_ms() - start < CONTROLLER_TIMEOUT_MS) {
        u8 status = inb(PS2_STATUS);
        if (!(status & STATUS_OUTPUT_FULL)) continue;
        u8 data = inb(PS2_DATA);
        if (status & STATUS_FROM_MOUSE) continue;
        *out = data;
        return true;
    }
    return false;
}

/* ---- the bytes: from the controller to the thread ------------------------------------------ */

#define RING_SIZE 64
static u8 ring[RING_SIZE];
static u32 ring_head, ring_tail;   /* free running; both under ring_lock */
static spinlock_t ring_lock = SPINLOCK_INIT;
static struct waitqueue kbd_wq;

/* Moves what the controller holds into the ring: the keyboard's bytes, not the mouse's. Called
   with ring_lock held, so the interrupt handler and the thread's poll never read the port at the
   same time. */
static void drain_controller(void) {
    for (int i = 0; i < DRAIN_MAX; i++) {
        u8 status = inb(PS2_STATUS);
        if (!(status & STATUS_OUTPUT_FULL)) break;
        u8 data = inb(PS2_DATA);
        if (status & STATUS_FROM_MOUSE) continue;            /* the mouse is not ours (yet) */
        if (ring_head - ring_tail < RING_SIZE) ring[ring_head++ % RING_SIZE] = data;   /* full: lost */
    }
}

static void keyboard_interrupt(struct interrupt_frame *f) {
    (void)f;
    u64 flags = spin_lock(&ring_lock);
    drain_controller();
    spin_unlock(&ring_lock, flags);
    waitqueue_wake_all(&kbd_wq);
    lapic_eoi();
}

/* ---- the terminal: key codes -> UTF-8 text ------------------------------------------------- */

/* key code -> character, without and with Shift (0 = no character) */
static const char normal[128] = {
    0, 0x1B, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', 0x08, '\t',
    'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\r', 0, 'a', 's',
    'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\', 'z', 'x', 'c', 'v',
    'b', 'n', 'm', ',', '.', '/', 0, '*', 0, ' ',
};
static const char shifted[128] = {
    0, 0x1B, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', 0x08, '\t',
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\r', 0, 'A', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|', 'Z', 'X', 'C', 'V',
    'B', 'N', 'M', '<', '>', '?', 0, '*', 0, ' ',
};

static u64 down[2];   /* the keys down now (codes 0-127) */
static bool caps;

static bool is_down(u16 code) { return down[code / 64] & (1ull << (code % 64)); }

/* value: 1 pressed, 2 repeated (the key was already down), 0 released */
static void terminal_key(u16 code, i32 value) {
    if (value == 0) return;
    if (code == KEY_CAPSLOCK) {
        if (value == 1) caps = !caps;
        return;
    }
    switch (code) {   /* the gray keys: the ANSI escape sequences terminals use */
    case KEY_KPENTER: tty_input("\r", 1); return;
    case KEY_UP: tty_input("\x1b[A", 3); return;
    case KEY_DOWN: tty_input("\x1b[B", 3); return;
    case KEY_RIGHT: tty_input("\x1b[C", 3); return;
    case KEY_LEFT: tty_input("\x1b[D", 3); return;
    case KEY_HOME: tty_input("\x1b[1~", 4); return;   /* as the Linux console (TERM=linux) */
    case KEY_END: tty_input("\x1b[4~", 4); return;
    case KEY_DELETE: tty_input("\x1b[3~", 4); return;
    default: break;
    }
    bool shift = is_down(KEY_LEFTSHIFT) || is_down(KEY_RIGHTSHIFT);
    bool ctrl = is_down(KEY_LEFTCTRL) || is_down(KEY_RIGHTCTRL);
    char c = (shift ? shifted : normal)[code];
    if (!c) return;
    if (caps && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) c ^= 0x20;
    if (ctrl && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) c = (char)((c & 0x1F));   /* Ctrl+letter */
    else if (ctrl && c == '\\') c = 0x1C;   /* Ctrl+\ */
    tty_input(&c, 1);
}

/* ---- the decoder: set-1 scan codes -> Linux key codes ------------------------------------- */

/* after E0 (0 = none: dropped; the fake shifts E0 2A / E0 36 the controller adds are among them) */
static const u8 e0_keys[128] = {
    [0x1C] = KEY_KPENTER, [0x1D] = KEY_RIGHTCTRL, [0x35] = KEY_KPSLASH, [0x37] = KEY_SYSRQ,
    [0x38] = KEY_RIGHTALT, [0x47] = KEY_HOME, [0x48] = KEY_UP, [0x49] = KEY_PAGEUP,
    [0x4B] = KEY_LEFT, [0x4D] = KEY_RIGHT, [0x4F] = KEY_END, [0x50] = KEY_DOWN,
    [0x51] = KEY_PAGEDOWN, [0x52] = KEY_INSERT, [0x53] = KEY_DELETE, [0x5B] = KEY_LEFTMETA,
    [0x5C] = KEY_RIGHTMETA, [0x5D] = KEY_COMPOSE,
};

/* without a prefix: 0x01-0x58 are the key code itself (Alt+SysRq, 0x54, aside); 0 = dropped */
static u16 plain_key(u8 sc) {
    if (sc == 0x54) return KEY_SYSRQ;
    if (sc >= 0x01 && sc <= 0x58) return sc;
    if (sc == 0x73) return KEY_RO;        /* ABNT2 /? */
    if (sc == 0x7E) return KEY_KPCOMMA;   /* ABNT2 keypad . */
    return 0;
}

/* One key event to evdev and the terminal. A make of a key already down is a repeat (value 2);
   a break of a key that is not down (pressed before the driver started) is dropped. */
static void key_event(u16 code, bool make) {
    u64 bit = 1ull << (code % 64);
    i32 value;
    if (make) {
        value = (down[code / 64] & bit) ? 2 : 1;
        down[code / 64] |= bit;
    } else {
        if (!(down[code / 64] & bit)) return;
        value = 0;
        down[code / 64] &= ~bit;
    }
    input_report(&input_keyboard, EV_KEY, code, value);
    input_report(&input_keyboard, EV_SYN, SYN_REPORT, 0);
    terminal_key(code, value);
}

/* Pause has no break code: E1 1D 45 E1 9D C5 is the whole press. */
static const u8 pause_rest[] = {0x1D, 0x45, 0xE1, 0x9D, 0xC5};
static u32 pause_pos;   /* bytes of pause_rest seen after its E1; 0 = not in a Pause sequence */
static bool after_e0;

static void decode(u8 b) {
    if (pause_pos) {
        if (b != pause_rest[pause_pos - 1]) {   /* not Pause after all: drop the sequence */
            pause_pos = 0;
            return;
        }
        if (++pause_pos <= sizeof pause_rest) return;
        pause_pos = 0;
        key_event(KEY_PAUSE, true);
        key_event(KEY_PAUSE, false);
        return;
    }
    if (b == 0xE1) {
        pause_pos = 1;
        after_e0 = false;
        return;
    }
    if (b == 0xE0) {
        after_e0 = true;
        return;
    }
    u8 sc = b & 0x7F;
    u16 code = after_e0 ? e0_keys[sc] : plain_key(sc);
    after_e0 = false;
    if (code) key_event(code, !(b & 0x80));
}

static void keyboard_thread(void *arg) {
    (void)arg;
    for (;;) {
        u8 bytes[RING_SIZE];
        u32 n = 0;
        u64 flags = spin_lock(&ring_lock);
        drain_controller();   /* the poll: whatever no interrupt brought */
        while (ring_tail != ring_head) bytes[n++] = ring[ring_tail++ % RING_SIZE];
        spin_unlock(&ring_lock, flags);
        for (u32 i = 0; i < n; i++) decode(bytes[i]);
        if (n) continue;
        flags = irq_save();
        if (ring_tail == ring_head) waitqueue_wait_timeout(&kbd_wq, POLL_MS);   /* an interrupt or the poll */
        irq_restore(flags);
    }
}

/* ---- start --------------------------------------------------------------------------------- */

/* Finds the controller and sets it up: keyboard enabled, its interrupt on, scan codes translated
   to set 1. The mouse port is left as the firmware set it. False when there is no controller. */
static bool controller_init(void) {
    if (inb(PS2_STATUS) == 0xFF) return false;   /* nothing on the port */
    if (!send_command(CMD_DISABLE_KBD)) return false;
    for (int i = 0; i < DRAIN_MAX && (inb(PS2_STATUS) & STATUS_OUTPUT_FULL); i++)
        (void)inb(PS2_DATA);                     /* stale bytes */
    u8 config;
    if (!send_command(CMD_READ_CONFIG) || !read_answer(&config)) return false;
    config = (u8)((config | CONFIG_KBD_IRQ | CONFIG_TRANSLATE) & ~CONFIG_KBD_DISABLED);
    return send_command(CMD_WRITE_CONFIG) && send_data(config);   /* this enables the keyboard again */
}

void keyboard_init(void) {
    if (!controller_init()) {
        kprintf("PS/2 controller: none\n");
        return;
    }
    struct thread *t = thread_create("keyboard", keyboard_thread, NULL);
    if (t) thread_detach(t);
    irq_set_handler(VECTOR_KEYBOARD, keyboard_interrupt);
    if (!ioapic_route_isa(1, VECTOR_KEYBOARD)) {
        irq_set_handler(VECTOR_KEYBOARD, NULL);
        static const char line[] = "PS/2 keyboard: no I/O APIC input for IRQ 1; polled\n";
        serial_write(line, sizeof line - 1);
    }
}
