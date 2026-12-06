/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * Keyboard layouts for the text terminal (kernel/dev/keymap.c). The tables are generated at build
 * time from assets/keymaps by tools/gen_keymaps.py (the compositor reads the same files); this is
 * what the generated source and the engine share.
 */
#ifndef OPALINE_KEYMAP_H
#define OPALINE_KEYMAP_H

#include <opaline/types.h>

#define KEYMAP_KEYS  128           /* key codes 0..127 */
#define KEYMAP_LEVELS 4            /* plain, Shift, AltGr, AltGr+Shift */
#define KM_DEAD      0x80000000u   /* a level that is a dead key: KM_DEAD | its index in keymap_dead_names */
#define KMF_CAPS     1             /* Caps Lock acts as Shift on this key */

struct keymap_key {
    u32 level[KEYMAP_LEVELS];      /* a code point, KM_DEAD | n, or 0: nothing */
    u8 flags;
};

struct keymap_combo {              /* dead key `dead` and character `base` make `result` */
    u8 dead;
    u32 base, result;
};

struct keymap {
    const char *name, *title;
    const struct keymap_key *keys; /* KEYMAP_KEYS entries, by key code */
    const u32 *dead;               /* per dead key: the character it gives alone; 0 = this layout has none */
};

/* generated (build/gen/keymaps.c) */
extern const struct keymap keymaps[];
extern const u32 keymap_count;
extern const char *const keymap_dead_names[];
extern const u32 keymap_ndead;
extern const struct keymap_combo keymap_combos[];
extern const u32 keymap_ncombos;

/* modifiers for keymap_text */
#define KM_SHIFT  1
#define KM_CAPS   2
#define KM_ALTGR  4

#define KEYMAP_NAME_MAX 32         /* the name buffer of the ioctls, with its NUL */
#define KEYMAP_TEXT_MAX 8          /* the most bytes one key press gives: two characters of 4 bytes */

/* ioctls on the terminal (/dev/console) to read and choose the layout, as Linux's _IOR/_IOW */
#define TIOC_KEYMAP_SET  0x40204F01u   /* _IOW('O', 1, char[32]): the layout's name */
#define TIOC_KEYMAP_GET  0x80204F02u   /* _IOR('O', 2, char[32]) */
#define TIOC_KEYMAP_LIST 0x81004F03u   /* _IOR('O', 3, char[256]): the names, one per line */
#define KEYMAP_LIST_MAX  256

void keymap_init(const char *cmdline);          /* the layout: `keymap=NAME` in the command line, else us */
bool keymap_select(const char *name);           /* false: no such layout (the current one stays) */
const char *keymap_current(void);
u32 keymap_list(char *buf, u32 size);           /* the names, one per line, as many as fit; the length */

/* The text of one key press (a press or a repeat), UTF-8 into out, the length in bytes (0: none yet:
   a dead key was pressed, or the key has no text). A dead key is remembered for the next call. */
u32 keymap_text(u16 code, u32 mods, char out[KEYMAP_TEXT_MAX]);
/* The character a key gives at the level the modifiers pick, without touching the dead key; 0 if none
   or dead. For the Ctrl combinations. */
u32 keymap_char(u16 code, u32 mods);
/* A key with no text of its own was pressed: a waiting dead key gives its own character first. */
u32 keymap_flush(char out[KEYMAP_TEXT_MAX]);
/* Backspace: drops a waiting dead key instead of deleting. True if there was one. */
bool keymap_cancel(void);

bool keymap_selftest(void);                     /* "ação, über, ñ" and the dead key rules, per layout */

#endif
