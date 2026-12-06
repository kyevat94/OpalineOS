/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * Keyboard layouts for the text terminal: from a key code and the modifiers to UTF-8 text, with
 * dead keys. The layouts are tables generated at build time from assets/keymaps (see
 * opaline/keymap.h); this file only reads them. The layout is chosen by `keymap=NAME` on the
 * command line at boot and by the terminal's TIOC_KEYMAP_SET ioctl later (loadkeys).
 */
#include <opaline/console.h>
#include <opaline/input.h>
#include <opaline/keymap.h>
#include <opaline/serial.h>
#include <opaline/spinlock.h>
#include <opaline/string.h>

static spinlock_t lock = SPINLOCK_INIT;
static const struct keymap *current;   /* never NULL once keymap_init ran; the first layout until then */
static u32 pending;                    /* a dead key waiting for the next key: its index + 1; 0 = none */

static const struct keymap *find(const char *name) {
    for (u32 i = 0; i < keymap_count; i++)
        if (!strcmp(keymaps[i].name, name)) return &keymaps[i];
    return NULL;
}

static const struct keymap *layout(void) { return current ? current : &keymaps[0]; }

/* Appends one character as UTF-8 and returns the bytes written. */
static u32 utf8(u32 cp, char *out) {
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | cp >> 6);
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | cp >> 12);
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | cp >> 18);
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* The level a key gives with these modifiers (0 for no key or no symbol). */
static u32 level_of(const struct keymap *km, u16 code, u32 mods) {
    if (code >= KEYMAP_KEYS) return 0;
    const struct keymap_key *k = &km->keys[code];
    bool shift = ((mods & KM_SHIFT) != 0) != (((mods & KM_CAPS) != 0) && (k->flags & KMF_CAPS));
    return k->level[((mods & KM_ALTGR) ? 2 : 0) + (shift ? 1 : 0)];
}

static u32 combine(u32 dead, u32 base) {
    for (u32 i = 0; i < keymap_ncombos; i++)
        if (keymap_combos[i].dead == dead && keymap_combos[i].base == base) return keymap_combos[i].result;
    return 0;
}

u32 keymap_char(u16 code, u32 mods) {
    u64 f = spin_lock(&lock);
    u32 sym = level_of(layout(), code, mods);
    spin_unlock(&lock, f);
    return sym & KM_DEAD ? 0 : sym;
}

u32 keymap_text(u16 code, u32 mods, char out[KEYMAP_TEXT_MAX]) {
    u64 f = spin_lock(&lock);
    const struct keymap *km = layout();
    u32 sym = level_of(km, code, mods), n = 0;
    if (sym & KM_DEAD) {
        u32 dead = sym & ~KM_DEAD;
        if (pending && pending - 1 == dead) {   /* the same dead key twice: its character once */
            n = utf8(km->dead[dead], out);
            pending = 0;
        } else {                                /* another: the waiting one gives its character first */
            if (pending) n = utf8(km->dead[pending - 1], out);
            pending = dead + 1;
        }
    } else if (sym) {
        if (pending) {
            u32 dead = pending - 1, made = sym == ' ' ? 0 : combine(dead, sym);
            pending = 0;
            if (made) {
                n = utf8(made, out);
            } else {                            /* the accent itself, then the character (space: just the accent) */
                n = utf8(km->dead[dead], out);
                if (sym != ' ') n += utf8(sym, out + n);
            }
        } else {
            n = utf8(sym, out);
        }
    }
    spin_unlock(&lock, f);
    return n;
}

u32 keymap_flush(char out[KEYMAP_TEXT_MAX]) {
    u64 f = spin_lock(&lock);
    u32 n = 0;
    if (pending) n = utf8(layout()->dead[pending - 1], out);
    pending = 0;
    spin_unlock(&lock, f);
    return n;
}

bool keymap_cancel(void) {
    u64 f = spin_lock(&lock);
    bool had = pending != 0;
    pending = 0;
    spin_unlock(&lock, f);
    return had;
}

bool keymap_select(const char *name) {
    const struct keymap *km = find(name);
    if (!km) return false;
    u64 f = spin_lock(&lock);
    current = km;
    pending = 0;
    spin_unlock(&lock, f);
    return true;
}

const char *keymap_current(void) { return layout()->name; }

u32 keymap_list(char *buf, u32 size) {
    u32 n = 0;
    for (u32 i = 0; i < keymap_count; i++) {
        u32 len = (u32)strlen(keymaps[i].name);
        if (n + len + 1 > size) break;
        memcpy(buf + n, keymaps[i].name, len);
        buf[n + len] = '\n';
        n += len + 1;
    }
    return n;
}

/* `keymap=NAME` as a whole word of the command line. */
void keymap_init(const char *cmdline) {
    static const char key[] = "keymap=";
    char name[KEYMAP_NAME_MAX];
    name[0] = 0;
    for (const char *p = cmdline; *p; p++) {
        if (strncmp(p, key, sizeof key - 1) || (p != cmdline && p[-1] != ' ')) continue;
        u32 n = 0;
        for (p += sizeof key - 1; *p && *p != ' ' && n < sizeof name - 1; p++) name[n++] = *p;
        name[n] = 0;
        break;
    }
    if (name[0] && !keymap_select(name)) {
        static const char warning[] = "Keyboard layout: unknown keymap= name; using us\n";
        serial_write(warning, sizeof warning - 1);
    }
    if (!current) keymap_select("us");
    static const char label[] = "Keyboard layout: ";   /* serial only: the screen shows nothing new at every boot */
    const char *name_now = keymap_current();
    serial_write(label, sizeof label - 1);
    serial_write(name_now, strlen(name_now));
    serial_write("\n", 1);
}

/* ---- self-test ---------------------------------------------------------------------------- */

#define Q(c) {c, 0}               /* a key, no modifier */
#define SH(c) {c, KM_SHIFT}
#define AG(c) {c, KM_ALTGR}
#define CAPS_(c) {c, KM_CAPS}
#define CAPS_AG(c) {c, KM_CAPS | KM_ALTGR}
#define CAPS_SH(c) {c, KM_CAPS | KM_SHIFT}
#define AGSH(c) {c, KM_ALTGR | KM_SHIFT}
/* the keys the tests press (Linux key codes) */
enum { K_6 = 7, K_E = 18, K_R = 19, K_U = 22, K_Y = 21, K_O = 24, K_LBRACE = 26, K_A = 30, K_SEMI = 39, K_APOS = 40,
       K_GRAVE = 41, K_X = 45, K_C = 46, K_B = 48, K_N = 49, K_COMMA = 51, K_SLASH = 53, K_SPACE = 57,
       K_LSGT = 86 };

struct step { u16 code; u32 mods; };
struct keymap_case { const char *layout; const char *what; const struct step *steps; u32 nsteps; const char *want; };

#define CASE(layout, what, want, ...) \
    {layout, what, (const struct step[]){__VA_ARGS__}, sizeof((const struct step[]){__VA_ARGS__}) / sizeof(struct step), want}

static const struct keymap_case cases[] = {
    /* the stage's criterion: "ação, über, ñ" in every layout that can type it */
    CASE("abnt2", "ação, über, ñ", "a\xC3\xA7\xC3\xA3o, \xC3\xBC" "ber, \xC3\xB1",
         Q(K_A), Q(K_SEMI), Q(K_APOS), Q(K_A), Q(K_O), Q(K_COMMA), Q(K_SPACE),
         SH(K_6), Q(K_U), Q(K_B), Q(K_E), Q(K_R), Q(K_COMMA), Q(K_SPACE), Q(K_APOS), Q(K_N)),
    CASE("us-intl", "ação, über, ñ (dead keys)", "a\xC3\xA7\xC3\xA3o, \xC3\xBC" "ber, \xC3\xB1",
         Q(K_A), Q(K_APOS), Q(K_C), SH(K_GRAVE), Q(K_A), Q(K_O), Q(K_COMMA), Q(K_SPACE),
         SH(K_APOS), Q(K_U), Q(K_B), Q(K_E), Q(K_R), Q(K_COMMA), Q(K_SPACE), SH(K_GRAVE), Q(K_N)),
    CASE("us-intl", "ç and ñ with AltGr", "\xC3\xA7\xC3\xB1\xC3\x87", AG(K_COMMA), AG(K_N), AGSH(K_COMMA)),
    CASE("us", "plain ASCII", "a'c~^\"`<>", Q(K_A), Q(K_APOS), Q(K_C), SH(K_GRAVE), SH(K_6), SH(K_APOS),
         Q(K_GRAVE), Q(K_LSGT), SH(K_LSGT)),
    CASE("us", "AltGr gives nothing", "xy", Q(K_X), AG(K_E), Q(K_Y), AG(K_A)),
    /* dead keys, US-International */
    CASE("us-intl", "dead key then space", "'\"`~^",
         Q(K_APOS), Q(K_SPACE), SH(K_APOS), Q(K_SPACE), Q(K_GRAVE), Q(K_SPACE), SH(K_GRAVE), Q(K_SPACE),
         SH(K_6), Q(K_SPACE)),
    CASE("us-intl", "dead key then a letter it cannot accent", "'x`b", Q(K_APOS), Q(K_X), Q(K_GRAVE), Q(K_B)),
    CASE("us-intl", "the same dead key twice", "'", Q(K_APOS), Q(K_APOS)),
    CASE("us-intl", "two different dead keys", "'\xC3\xA8", Q(K_APOS), Q(K_GRAVE), Q(K_E)),
    CASE("us-intl", "accented capitals", "\xC3\x89\xC3\x8A\xC3\x8B", Q(K_APOS), SH(K_E), SH(K_6), SH(K_E),
         SH(K_APOS), SH(K_E)),
    CASE("us-intl", "Caps Lock: letters follow it, AltGr too", "\xC3\x89\xC3\x89", Q(K_APOS), CAPS_(K_E), CAPS_AG(K_E)),
    CASE("us-intl", "Caps Lock with Shift is lower case", "e", CAPS_SH(K_E)),
    CASE("us-intl", "Caps Lock does not touch the digit row", "1", CAPS_(2)),
    CASE("us-intl", "a dead key then AltGr character", "'\xC3\xB1", Q(K_APOS), AG(K_N)),
    /* ABNT2 */
    CASE("abnt2", "ç and Ç", "\xC3\xA7\xC3\x87\xC3\x87\xC3\xA7", Q(K_SEMI), SH(K_SEMI), CAPS_(K_SEMI), CAPS_SH(K_SEMI)),
    CASE("abnt2", "the ABNT2 keys", "/?\xC2\xB0.", Q(89), SH(89), AG(89), Q(121)),
    CASE("abnt2", "the quote key, ª and º", "'\"\xC2\xAA\xC2\xBA", Q(K_GRAVE), SH(K_GRAVE), AG(27), AG(43)),
    CASE("abnt2", "dead key then space is the spacing accent", "\xC2\xB4`~^\xC2\xA8",
         Q(K_LBRACE), Q(K_SPACE), SH(K_LBRACE), Q(K_SPACE), Q(K_APOS), Q(K_SPACE), SH(K_APOS), Q(K_SPACE),
         SH(K_6), Q(K_SPACE)),
    CASE("abnt2", "dead key then a letter it cannot accent", "\xC2\xB4x", Q(K_LBRACE), Q(K_X)),
    CASE("abnt2", "acute and c make ç", "\xC3\xA7\xC3\x87", Q(K_LBRACE), Q(K_C), Q(K_LBRACE), SH(K_C)),
    CASE("abnt2", "tilde makes ã õ ñ", "\xC3\xA3\xC3\xB5\xC3\xB1\xC3\x83", Q(K_APOS), Q(K_A), Q(K_APOS), Q(K_O),
         Q(K_APOS), Q(K_N), Q(K_APOS), SH(K_A)),
    CASE("abnt2", "AltGr symbols", "/?\xE2\x82\xAC\xC2\xB9\xC2\xA3", AG(16), AG(17), AG(K_E), AG(2), AG(5)),
};

static bool run_case(const struct keymap_case *c) {
    if (!keymap_select(c->layout)) return false;
    char got[64];
    u32 n = 0;
    for (u32 i = 0; i < c->nsteps; i++) {
        char out[KEYMAP_TEXT_MAX];
        u32 k = keymap_text(c->steps[i].code, c->steps[i].mods, out);
        if (n + k >= sizeof got) return false;
        memcpy(got + n, out, k);
        n += k;
    }
    got[n] = 0;
    char flushed[KEYMAP_TEXT_MAX];
    if (keymap_flush(flushed)) return false;   /* every case ends with no dead key waiting */
    if (!strcmp(got, c->want)) return true;
    kprintf("keymap: %s, %s: got \"%s\", wanted \"%s\"\n", c->layout, c->what, got, c->want);
    return false;
}

bool keymap_selftest(void) {
    bool ok = true;
    const struct keymap *saved = layout();
    for (u32 i = 0; i < sizeof cases / sizeof cases[0]; i++) ok &= run_case(&cases[i]);
    /* a waiting dead key: flushed (a key with no text), dropped (Backspace), gone with the layout */
    char out[KEYMAP_TEXT_MAX];
    keymap_select("us-intl");
    keymap_text(K_APOS, 0, out);
    ok &= keymap_flush(out) == 1 && out[0] == '\'' && !keymap_cancel();
    keymap_text(K_APOS, 0, out);
    ok &= keymap_cancel() && keymap_text(K_A, 0, out) == 1 && out[0] == 'a';
    keymap_text(K_APOS, 0, out);
    keymap_select("us-intl");
    ok &= keymap_text(K_E, 0, out) == 1 && out[0] == 'e';   /* choosing a layout forgets the dead key */
    ok &= !keymap_select("no-such-layout") && !strcmp(keymap_current(), "us-intl");
    ok &= keymap_text(KEYMAP_KEYS, 0, out) == 0 && keymap_char(K_A, KM_SHIFT) == 'A' && keymap_char(K_APOS, 0) == 0;
    keymap_select(saved->name);
    if (!ok) kprintf("keymap: self-test FAILED\n");
    return ok;
}
