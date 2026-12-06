/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * PS/2 keyboard and mouse: the i8042 controller, scan code set 1 (the controller translates) and
 * the IntelliMouse wheel protocol, by interrupt.
 *
 * The IRQ 1 and IRQ 12 handlers only move the controller's bytes into two rings (the controller
 * marks the mouse's) and wake the PS/2 thread. The thread decodes the keyboard's into Linux key
 * codes, reports them on /dev/input/event0 (evdev) and turns them into UTF-8 text for the terminal
 * (through the layout of keymap.c: US, US-International, ABNT2); it assembles the mouse's into packets
 * and reports them on /dev/input/event1. The thread also drains the controller itself every 10 ms, so a
 * lost interrupt, or a machine where an IRQ cannot be routed, still has a keyboard and a mouse. Every
 * wait on the controller is bounded: without an i8042 (port 0x64 reads 0xFF) the boot goes on without a
 * keyboard, without a mouse on the aux port it goes on with the keyboard alone. USB keyboards and mice
 * come in E13.
 */
#include <opaline/arch/apic.h>
#include <opaline/arch/cpu.h>
#include <opaline/arch/idt.h>
#include <opaline/arch/ioapic.h>
#include <opaline/console.h>
#include <opaline/input.h>
#include <opaline/keymap.h>
#include <opaline/sched.h>
#include <opaline/serial.h>
#include <opaline/spinlock.h>
#include <opaline/string.h>
#include <opaline/vfs.h>

#define PS2_DATA    0x60
#define PS2_STATUS  0x64   /* read: status; write: a controller command */
#define STATUS_OUTPUT_FULL 0x01
#define STATUS_INPUT_FULL  0x02
#define STATUS_FROM_MOUSE  0x20

#define CMD_READ_CONFIG   0x20
#define CMD_WRITE_CONFIG  0x60
#define CMD_DISABLE_AUX   0xA7
#define CMD_ENABLE_AUX    0xA8
#define CMD_DISABLE_KBD   0xAD
#define CMD_ENABLE_KBD    0xAE
#define CMD_WRITE_AUX     0xD4   /* the next data byte goes to the mouse */
#define CONFIG_KBD_IRQ       0x01
#define CONFIG_AUX_IRQ       0x02
#define CONFIG_KBD_DISABLED  0x10
#define CONFIG_AUX_DISABLED  0x20
#define CONFIG_TRANSLATE     0x40

/* the mouse's commands and answers */
#define MOUSE_ACK           0xFA
#define MOUSE_GET_ID        0xF2
#define MOUSE_SET_RATE      0xF3
#define MOUSE_ENABLE        0xF4   /* streaming on */
#define MOUSE_SET_DEFAULTS  0xF6   /* streaming off, rate 100, resolution 4/mm */
#define MOUSE_ID_WHEEL      3      /* an IntelliMouse after the knock: 4-byte packets */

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

/* The next byte from the mouse, until CONTROLLER_TIMEOUT_MS after `start`; the keyboard's are dropped. */
static bool read_mouse_byte(u64 start, u8 *out) {
    while (time_ms() - start < CONTROLLER_TIMEOUT_MS) {
        u8 status = inb(PS2_STATUS);
        if (!(status & STATUS_OUTPUT_FULL)) continue;
        u8 data = inb(PS2_DATA);
        if (!(status & STATUS_FROM_MOUSE)) continue;
        *out = data;
        return true;
    }
    return false;
}

/* One byte to the mouse and its acknowledgement. Bytes before the ACK (a packet of a stream the
   firmware left on) are skipped; the whole wait is bounded. */
static bool mouse_send(u8 byte) {
    if (!send_command(CMD_WRITE_AUX) || !send_data(byte)) return false;
    u64 start = time_ms();
    u8 answer;
    while (read_mouse_byte(start, &answer))
        if (answer == MOUSE_ACK) return true;
    return false;
}

/* ---- the bytes: from the controller to the thread ------------------------------------------ */

#define RING_SIZE 64
struct ring {
    u8 bytes[RING_SIZE];
    u32 head, tail;   /* free running */
};
static struct ring kbd_ring, mouse_ring;   /* both under ring_lock */
static spinlock_t ring_lock = SPINLOCK_INIT;
static struct waitqueue ps2_wq;

static void ring_put(struct ring *r, u8 b) {
    if (r->head - r->tail < RING_SIZE) r->bytes[r->head++ % RING_SIZE] = b;   /* full: lost */
}

static u32 ring_take(struct ring *r, u8 *out) {
    u32 n = 0;
    while (r->tail != r->head) out[n++] = r->bytes[r->tail++ % RING_SIZE];
    return n;
}

static bool ring_empty(const struct ring *r) { return r->tail == r->head; }

/* Moves what the controller holds into the rings, the mouse's bytes apart from the keyboard's.
   Called with ring_lock held, so the interrupt handlers and the thread's poll never read the port
   at the same time. */
static void drain_controller(void) {
    for (int i = 0; i < DRAIN_MAX; i++) {
        u8 status = inb(PS2_STATUS);
        if (!(status & STATUS_OUTPUT_FULL)) break;
        u8 data = inb(PS2_DATA);
        ring_put((status & STATUS_FROM_MOUSE) ? &mouse_ring : &kbd_ring, data);
    }
}

/* IRQ 1 and IRQ 12: either one drains both devices' bytes. */
static void controller_interrupt(struct interrupt_frame *f) {
    (void)f;
    u64 flags = spin_lock(&ring_lock);
    drain_controller();
    spin_unlock(&ring_lock, flags);
    waitqueue_wake_all(&ps2_wq);
    lapic_eoi();
}

/* ---- the terminal: key codes -> UTF-8 text ------------------------------------------------- */

/* The text comes from the layout (kernel/dev/keymap.c: US, US-International, ABNT2, dead keys); the
   keys that are not text (Enter, Tab, Esc, Backspace, the gray keys) and the Ctrl combinations are
   the same in every layout. */

static u64 down[2];   /* the keys down now (codes 0-127) */
static bool caps;

static bool is_down(u16 code) { return down[code / 64] & (1ull << (code % 64)); }

/* A key that is not text arrives while a dead key waits: the dead key's own character goes first. */
static void flush_dead(void) {
    char text[KEYMAP_TEXT_MAX];
    u32 n = keymap_flush(text);
    if (n) tty_input(text, n);
}

static void send_key(const char *bytes, u32 n) {
    flush_dead();
    tty_input(bytes, n);
}

/* value: 1 pressed, 2 repeated (the key was already down), 0 released */
static void terminal_key(u16 code, i32 value) {
    if (value == 0) return;
    if (code == KEY_CAPSLOCK) {
        if (value == 1) caps = !caps;
        return;
    }
    switch (code) {
    case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT: case KEY_LEFTCTRL: case KEY_RIGHTCTRL: case KEY_LEFTALT:
    case KEY_RIGHTALT: case KEY_LEFTMETA: case KEY_RIGHTMETA: case KEY_COMPOSE:
        return;   /* modifiers: they change what the next key gives, and do nothing alone */
    case KEY_BACKSPACE:   /* with a dead key waiting, it only drops that */
        if (!keymap_cancel()) tty_input("\b", 1);
        return;
    case KEY_ESC: send_key("\x1b", 1); return;
    case KEY_TAB: send_key("\t", 1); return;
    case KEY_ENTER: case KEY_KPENTER: send_key("\r", 1); return;
    case KEY_UP: send_key("\x1b[A", 3); return;   /* the gray keys: the ANSI escape sequences terminals use */
    case KEY_DOWN: send_key("\x1b[B", 3); return;
    case KEY_RIGHT: send_key("\x1b[C", 3); return;
    case KEY_LEFT: send_key("\x1b[D", 3); return;
    case KEY_HOME: send_key("\x1b[1~", 4); return;   /* as the Linux console (TERM=linux) */
    case KEY_END: send_key("\x1b[4~", 4); return;
    case KEY_DELETE: send_key("\x1b[3~", 4); return;
    default: break;
    }
    u32 mods = ((is_down(KEY_LEFTSHIFT) || is_down(KEY_RIGHTSHIFT)) ? KM_SHIFT : 0) | (caps ? KM_CAPS : 0)
             | (is_down(KEY_RIGHTALT) ? KM_ALTGR : 0);
    if (is_down(KEY_LEFTCTRL) || is_down(KEY_RIGHTCTRL)) {   /* Ctrl: the ASCII character of the key, as a control code */
        u32 ch = keymap_char(code, mods);
        if (!ch || ch >= 0x80) return;
        char c = (char)ch;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) c = (char)(c & 0x1F);   /* Ctrl+letter */
        else if (c == '\\') c = 0x1C;   /* Ctrl+backslash */
        send_key(&c, 1);
        return;
    }
    char text[KEYMAP_TEXT_MAX];
    u32 n = keymap_text(code, mods, text);
    if (n) tty_input(text, n);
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
    /* a reader holding EVIOCGRAB gets the keys alone, as on Linux: none reach the text terminal */
    if (!__atomic_load_n(&input_keyboard.grab, __ATOMIC_RELAXED)) terminal_key(code, value);
}

/* Pause has no break code: E1 1D 45 E1 9D C5 is the whole press. */
static const u8 pause_rest[] = {0x1D, 0x45, 0xE1, 0x9D, 0xC5};
static u32 pause_pos;   /* bytes of pause_rest seen after its E1; 0 = not in a Pause sequence */
static bool after_e0;

static void decode(u8 b) {
    if (pause_pos) {
        if (b == pause_rest[pause_pos - 1]) {
            if (++pause_pos <= sizeof pause_rest) return;
            pause_pos = 0;
            key_event(KEY_PAUSE, true);
            key_event(KEY_PAUSE, false);
            return;
        }
        pause_pos = 0;   /* not Pause after all: this byte is decoded as any other */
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

/* ---- the mouse: packets -> evdev ----------------------------------------------------------- */

static u32 packet_size;   /* 3 bytes, 4 with the wheel; 0: no mouse */
static u8 packet[4];
static u32 packet_len;    /* the bytes of `packet` received so far */
static u8 mouse_buttons;  /* the buttons last reported down: bit 0 left, 1 right, 2 middle */

/* One packet: byte 0 buttons, signs and overflows; 1 X; 2 Y (up is positive); 3 the wheel
   (its low 4 bits, down is positive). Only changes are reported, then one SYN_REPORT. */
static void mouse_packet(void) {
    static const u16 button_codes[3] = {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE};
    u8 flags = packet[0];
    if (flags & 0xC0) return;   /* X or Y overflowed: the deltas mean nothing */
    i32 dx = packet[1] - ((flags & 0x10) ? 256 : 0);   /* 9-bit signed: the sign bits are in byte 0 */
    i32 dy = packet[2] - ((flags & 0x20) ? 256 : 0);
    i32 dz = 0;
    if (packet_size == 4) {
        dz = packet[3] & 0x0F;
        if (dz & 0x08) dz -= 16;
    }
    bool reported = false;
    u8 buttons = flags & 0x07;
    for (u32 i = 0; i < 3; i++) {
        if (!((buttons ^ mouse_buttons) & (1u << i))) continue;
        input_report(&input_mouse, EV_KEY, button_codes[i], (buttons >> i) & 1);
        reported = true;
    }
    mouse_buttons = buttons;
    if (dx) input_report(&input_mouse, EV_REL, REL_X, dx);
    if (dy) input_report(&input_mouse, EV_REL, REL_Y, -dy);         /* evdev: down is positive */
    if (dz) input_report(&input_mouse, EV_REL, REL_WHEEL, -dz);     /* evdev: up is positive */
    if (reported || dx || dy || dz) input_report(&input_mouse, EV_SYN, SYN_REPORT, 0);
}

#define PACKET_GAP_MS 50   /* a packet's bytes come within a millisecond or two; a longer gap lost one */

static void mouse_byte(u8 b) {
    static u64 last_ms;
    if (!packet_size) return;                      /* no mouse set up: stray bytes */
    u64 now = time_ms();   /* taken from the ring by the thread: up to POLL_MS late, far below the gap */
    if (packet_len && now - last_ms > PACKET_GAP_MS) packet_len = 0;   /* a byte of this packet was lost */
    last_ms = now;
    if (packet_len == 0 && !(b & 0x08)) return;    /* byte 0 always has bit 3: resynchronise */
    packet[packet_len++] = b;
    if (packet_len < packet_size) return;
    packet_len = 0;
    mouse_packet();
}

/* ---- the thread ---------------------------------------------------------------------------- */

static void ps2_thread(void *arg) {
    (void)arg;
    for (;;) {
        u8 keys[RING_SIZE], moves[RING_SIZE];
        u64 flags = spin_lock(&ring_lock);
        drain_controller();   /* the poll: whatever no interrupt brought */
        u32 nkeys = ring_take(&kbd_ring, keys);
        u32 nmoves = ring_take(&mouse_ring, moves);
        spin_unlock(&ring_lock, flags);
        for (u32 i = 0; i < nkeys; i++) decode(keys[i]);
        for (u32 i = 0; i < nmoves; i++) mouse_byte(moves[i]);
        if (nkeys || nmoves) continue;
        flags = irq_save();
        if (ring_empty(&kbd_ring) && ring_empty(&mouse_ring))
            waitqueue_wait_timeout(&ps2_wq, POLL_MS);   /* an interrupt or the poll */
        irq_restore(flags);
    }
}

/* ---- start --------------------------------------------------------------------------------- */

/* Sets up the mouse on the aux port: defaults, the IntelliMouse knock (rates 200, 100, 80), its
   ID (3: a wheel, 4-byte packets), then streaming. False when no mouse answers. */
static bool mouse_init(void) {
    static const u8 knock[] = {200, 100, 80};
    if (!send_command(CMD_ENABLE_AUX) || !mouse_send(MOUSE_SET_DEFAULTS)) return false;
    for (u32 i = 0; i < sizeof knock; i++)
        if (!mouse_send(MOUSE_SET_RATE) || !mouse_send(knock[i])) return false;
    u8 id;
    if (!mouse_send(MOUSE_GET_ID) || !read_mouse_byte(time_ms(), &id)) return false;
    packet_size = id == MOUSE_ID_WHEEL ? 4 : 3;
    if (mouse_send(MOUSE_ENABLE)) return true;
    packet_size = 0;
    return false;
}

/* Sets up the controller (keyboard already disabled by the caller): keyboard enabled, its interrupt on, scan codes translated
   to set 1; the mouse, if one answers, set up and its interrupt on, else the aux port off. False
   when a step timed out. */
static bool controller_setup(bool *mouse) {
    if (!send_command(CMD_DISABLE_AUX)) return false;
    for (int i = 0; i < DRAIN_MAX && (inb(PS2_STATUS) & STATUS_OUTPUT_FULL); i++)
        (void)inb(PS2_DATA);                     /* stale bytes */
    u8 config;
    if (!send_command(CMD_READ_CONFIG) || !read_answer(&config)) return false;
    *mouse = mouse_init();                       /* the keyboard is still off: its bytes cannot mix in */
    if (!*mouse && !send_command(CMD_DISABLE_AUX)) return false;
    config = (u8)((config | CONFIG_KBD_IRQ | CONFIG_TRANSLATE) & ~CONFIG_KBD_DISABLED);
    if (*mouse) config = (u8)((config | CONFIG_AUX_IRQ) & ~CONFIG_AUX_DISABLED);
    else config = (u8)((config | CONFIG_AUX_DISABLED) & ~CONFIG_AUX_IRQ);
    return send_command(CMD_WRITE_CONFIG) && send_data(config);   /* this enables the keyboard again */
}

enum { CONTROLLER_NONE, CONTROLLER_FAILED, CONTROLLER_OK };

/* Finds the controller and sets it up. When a step after the keyboard was disabled fails, one
   best-effort try (bounded waits) gives the keyboard back: enabled, its interrupt on, translated. */
static int controller_init(bool *mouse) {
    if (inb(PS2_STATUS) == 0xFF) return CONTROLLER_NONE;   /* nothing on the port */
    if (!send_command(CMD_DISABLE_KBD)) return CONTROLLER_NONE;   /* no answer at all */
    if (controller_setup(mouse)) return CONTROLLER_OK;
    *mouse = false;
    packet_size = 0;
    u8 config;
    if (send_command(CMD_ENABLE_KBD) && send_command(CMD_READ_CONFIG) && read_answer(&config)) {
        config = (u8)((config | CONFIG_KBD_IRQ | CONFIG_TRANSLATE) & ~CONFIG_KBD_DISABLED);
        if (send_command(CMD_WRITE_CONFIG)) (void)send_data(config);
    }
    return CONTROLLER_FAILED;
}

/* Routes the device's IRQ to the shared handler; without an I/O APIC input for it, the poll alone serves it. */
static void route_irq(u8 isa_irq, u8 vector, const char *polled_line) {
    irq_set_handler(vector, controller_interrupt);
    if (ioapic_route_isa(isa_irq, vector)) return;
    irq_set_handler(vector, NULL);
    serial_write(polled_line, strlen(polled_line));
}

void keyboard_init(void) {
    bool mouse = false;
    int state = controller_init(&mouse);
    if (state == CONTROLLER_NONE) {
        kprintf("PS/2 controller: none\n");
        return;
    }
    if (state == CONTROLLER_FAILED)   /* the keyboard was given back as far as the controller let us */
        kprintf("PS/2 controller: setup failed; keyboard only, best effort\n");
    const char *line = !mouse ? "PS/2 mouse: none\n"
                       : packet_size == 4 ? "PS/2 mouse: IntelliMouse (wheel)\n" : "PS/2 mouse: no wheel\n";
    serial_write(line, strlen(line));
    struct thread *t = thread_create("ps2", ps2_thread, NULL);
    if (t) thread_detach(t);
    route_irq(1, VECTOR_KEYBOARD, "PS/2 keyboard: no I/O APIC input for IRQ 1; polled\n");
    if (mouse) route_irq(12, VECTOR_MOUSE, "PS/2 mouse: no I/O APIC input for IRQ 12; polled\n");
}
