# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The OpalineOS authors
"""Reads the keyboard layouts of assets/keymaps (format: assets/keymaps/README.md) and writes the
kernel's table for the text terminal as C source.

    python tools/gen_keymaps.py [OUT.c]     # default: build/gen/keymaps.c

tools/build.py calls generate() and compiles the result into the kernel; the table's types are in
kernel/include/opaline/keymap.h.
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KEYMAPS = os.path.join(ROOT, "assets", "keymaps")
KEYS = 128          # key codes 0..127 (KEYMAP_KEYS in keymap.h)
LEVELS = 4          # plain, Shift, AltGr, AltGr+Shift
NAME_RE = re.compile(r"[a-z0-9][a-z0-9-]{0,14}\Z")


class KeymapError(Exception):
    pass


def fields(path):
    """The (line number, fields) of every non-empty line, a field that is only `#` starting a comment."""
    with open(path, encoding="utf-8") as f:
        for number, line in enumerate(f.read().split("\n"), 1):
            words = line.split()
            if "#" in words:
                words = words[:words.index("#")]
            if words:
                yield number, words


def symbol(token, where, dead_names=None):
    """A symbol as a code point; a dead key as ("dead", name); `none` as 0."""
    if token == "none":
        return 0
    if token == "space":
        return 0x20
    if token.startswith("dead:"):
        if dead_names is None or token[5:] not in dead_names:
            raise KeymapError(f"{where}: {token}: a dead key this layout does not declare with `dead`")
        return ("dead", token[5:])
    if re.fullmatch(r"U\+[0-9A-Fa-f]{4,6}", token):
        cp = int(token[2:], 16)
    elif len(token) == 1:
        cp = ord(token)
    else:
        raise KeymapError(f"{where}: {token!r} is not a symbol (one character, U+XXXX, space, dead:NAME or none)")
    if cp > 0x10FFFF or 0xD800 <= cp <= 0xDFFF or cp == 0:
        raise KeymapError(f"{where}: U+{cp:04X} is not a character")
    return cp


def parse_dead_keys(path):
    """[(dead name, base, result)] from dead-keys.txt."""
    combos, seen = [], set()
    for number, words in fields(path):
        where = f"{os.path.basename(path)}:{number}"
        if words[0] != "combine" or len(words) != 4:
            raise KeymapError(f"{where}: expected `combine DEAD BASE RESULT`")
        dead, base, result = words[1], symbol(words[2], where), symbol(words[3], where)
        if not NAME_RE.match(dead) or isinstance(base, tuple) or isinstance(result, tuple) or not base or not result:
            raise KeymapError(f"{where}: bad combine line")
        if (dead, base) in seen:
            raise KeymapError(f"{where}: {dead} + {chr(base)} is combined twice")
        seen.add((dead, base))
        combos.append((dead, base, result))
    return combos


def parse_layout(path, dead_all):
    """A layout: {"name", "title", "dead": {name: standalone}, "keys": {code: (levels, caps)}}."""
    base = os.path.basename(path)
    layout = {"name": None, "title": None, "dead": {}, "keys": {}}
    for number, words in fields(path):
        where = f"{base}:{number}"
        d = words[0]
        if d == "name" and len(words) == 2:
            layout["name"] = words[1]
        elif d == "title" and len(words) >= 2:
            layout["title"] = " ".join(words[1:])
        elif d == "dead" and len(words) == 3:
            if words[1] not in dead_all:
                raise KeymapError(f"{where}: no dead key {words[1]!r} in dead-keys.txt")
            cp = symbol(words[2], where)
            if isinstance(cp, tuple) or not cp:
                raise KeymapError(f"{where}: a dead key's character must be a character")
            layout["dead"][words[1]] = cp
        elif d == "key" and len(words) >= 3:
            if not words[1].isdigit() or int(words[1]) >= KEYS or int(words[1]) == 0:
                raise KeymapError(f"{where}: key code {words[1]!r} is not in 1..{KEYS - 1}")
            code = int(words[1])
            caps = words[-1] == "caps"
            levels = [symbol(t, where, layout["dead"]) for t in (words[2:-1] if caps else words[2:])]
            if len(levels) > LEVELS:
                raise KeymapError(f"{where}: more than {LEVELS} levels")
            if code in layout["keys"]:
                raise KeymapError(f"{where}: key {code} is declared twice")
            layout["keys"][code] = (levels + [0] * (LEVELS - len(levels)), caps)
        else:
            raise KeymapError(f"{where}: cannot understand {' '.join(words)!r}")
    stem = base[:-len(".keymap")]
    if layout["name"] != stem or not NAME_RE.match(stem):
        raise KeymapError(f"{base}: `name` must be {stem!r}, the file's name (lower case, digits, hyphens; 15 at most)")
    if not layout["title"]:
        raise KeymapError(f"{base}: no `title`")
    return layout


def load(folder=KEYMAPS):
    """(layouts sorted by name, dead key names sorted, combos sorted) from a folder of layouts."""
    combos = parse_dead_keys(os.path.join(folder, "dead-keys.txt"))
    dead_names = sorted({c[0] for c in combos})
    layouts = [parse_layout(os.path.join(folder, n), set(dead_names))
               for n in sorted(os.listdir(folder)) if n.endswith(".keymap")]
    if not layouts:
        raise KeymapError(f"{folder}: no layouts")
    return layouts, dead_names, sorted(combos)


def c_ident(name):
    return re.sub(r"[^a-z0-9]", "_", name)


def render(layouts, dead_names, combos):
    index = {n: i for i, n in enumerate(dead_names)}
    out = ["/* Generated by tools/gen_keymaps.py from assets/keymaps: do not edit. */",
           "#include <opaline/keymap.h>", "",
           f"const u32 keymap_ndead = {len(dead_names)};",
           "const char *const keymap_dead_names[] = {" + ", ".join(f'"{n}"' for n in dead_names) + "};", "",
           f"const u32 keymap_ncombos = {len(combos)};",
           "const struct keymap_combo keymap_combos[] = {"]
    out += [f"    {{{index[d]}, 0x{b:04X}, 0x{r:04X}}}," for d, b, r in combos]
    out += ["};", ""]

    def level(v):
        return f"KM_DEAD | {index[v[1]]}" if isinstance(v, tuple) else f"0x{v:04X}" if v else "0"

    for lay in layouts:
        ident = c_ident(lay["name"])
        out.append(f"static const struct keymap_key {ident}_keys[KEYMAP_KEYS] = {{")
        for code in sorted(lay["keys"]):
            levels, caps = lay["keys"][code]
            out.append(f"    [{code}] = {{{{{', '.join(level(v) for v in levels)}}}, {'KMF_CAPS' if caps else '0'}}},")
        out += ["};"]
        out.append(f"static const u32 {ident}_dead[] = {{"
                   + ", ".join(f"0x{lay['dead'].get(n, 0):04X}" for n in dead_names) + "};")
        out.append("")
    out.append(f"const u32 keymap_count = {len(layouts)};")
    out.append("const struct keymap keymaps[] = {")
    for lay in layouts:
        ident = c_ident(lay["name"])
        title = lay["title"].replace("\\", "\\\\").replace('"', '\\"')
        out.append(f'    {{"{lay["name"]}", "{title}", {ident}_keys, {ident}_dead}},')
    out += ["};", ""]
    return "\n".join(out)


def generate(out_path, folder=KEYMAPS):
    """Writes the table to out_path, unless it is already what would be written (so the build sees no change)."""
    text = render(*load(folder))
    if os.path.isfile(out_path):
        with open(out_path, encoding="utf-8", newline="") as f:
            if f.read() == text:
                return False
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    return True


if __name__ == "__main__":
    target = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "build", "gen", "keymaps.c")
    try:
        generate(target)
    except KeymapError as e:
        sys.exit(f"ERROR: {e}")
    print(f"OK: {target}")
