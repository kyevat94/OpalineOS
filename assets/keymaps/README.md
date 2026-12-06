# Keyboard layouts

The one source of the keyboard layouts (`project.md` 7.4). The kernel's text terminal gets a table
generated from these files at build time (`tools/gen_keymaps.py`, run by `tools/build.py`); the
compositor (E8.6) reads the same files. A new layout is a new `NAME.keymap` file and nothing else.

Keys are Linux evdev key codes (`/dev/input/event0`; 0 to 127 here), and a layout says what each
key gives in four **levels**: plain, Shift, AltGr (`KEY_RIGHTALT`), AltGr+Shift. Text files, UTF-8,
one directive per line, fields separated by spaces. A field that is only `#` starts a comment.

## `NAME.keymap`

```
name abnt2                       # the name loadkeys and keymap= use; the file is NAME.keymap
title Portuguese (Brazil, ABNT2) # for people
dead acute ´                     # a dead key this layout has, and what it gives (see below)
key 39 ç Ç caps                  # key code, plain, Shift, [AltGr, [AltGr+Shift]], optional `caps`
```

A **symbol** is one of: a single character (`a`, `ç`, `´`); `U+XXXX` (a code point, needed for `#`
and for control characters); `space`; `dead:NAME` (a dead key declared by a `dead` line earlier in
the same file); `none` (nothing). Levels left out are `none`.

`caps` on a key means Caps Lock acts as Shift on it (the letters). Every level then follows the
Shift state XOR Caps Lock, so AltGr+e gives `É` with Caps Lock on, as on Linux.

## Dead keys

A dead key gives nothing at once; the next key decides:

- a character listed with it in `dead-keys.txt` (`combine acute e é`): that character, `é`;
- space, a character it cannot accent, or the same dead key again: **the character the layout's
  `dead` line names** (`dead acute '` in US-International gives `'` where ABNT2 gives `´`), then,
  for an unlisted character, that character as well (`'` then `x` gives `'x`; the same key twice
  gives one `'`);
- another dead key: the first one's character, and the second one now waits.

`dead-keys.txt` is shared by every layout: `combine DEAD BASE RESULT`, one line each.
