# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The OpalineOS authors
"""Reads tests/python/cpython_tests.txt, the subset of CPython's regression tests that runs on
OpalineOS (stage E7.5), run by tools/vm.py cpython_test().

Installed as /system/tests/python/cpython_tests.py next to the list. regrtest's --ignorefile has no
comment syntax (every line is a pattern), so the list keeps the comments and reasons and this
script derives the plain files from it:

    python3 cpython_tests.py ignorefile OUT   writes the ignore patterns, one per line
    python3 cpython_tests.py modules          prints the modules to run, one per line

The host imports parse() as well, so both sides read the list the same way.
"""
import os
import sys

LIST = os.path.join(os.path.dirname(os.path.abspath(__file__)), "cpython_tests.txt")


def parse(path=LIST):
    """Returns (modules, ignores, dropped): the modules in order as (name, seconds), a list of
    (pattern, reason) and a list of (module, reason) for the modules left out of the run.

    Format: '#' starts a comment line; "module NAME [SECONDS]" runs a module (SECONDS: about how
    long it takes under QEMU TCG, which balances the virtual machines; default 30); "drop NAME:
    REASON" documents a module left out; "reason: TEXT" starts a group of ignore patterns, one per line, until the next
    "reason:" line."""
    modules, ignores, dropped, reason = [], [], [], None
    with open(path, encoding="utf-8") as f:
        for n, raw in enumerate(f, 1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            if line.startswith("module "):
                words = line.split()
                modules.append((words[1], int(words[2]) if len(words) > 2 else 30))
            elif line.startswith("drop "):
                name, _, why = line[5:].partition(":")
                dropped.append((name.strip(), why.strip()))
            elif line.startswith("reason:"):
                reason = line[7:].strip()
            elif reason is None or " " in line:
                raise ValueError(f"{path}:{n}: an ignore pattern before any 'reason:' line, or with spaces")
            else:
                ignores.append((line, reason))
    return modules, ignores, dropped


def main(argv):
    modules, ignores, _ = parse()
    if argv[:1] == ["ignorefile"] and len(argv) == 2:
        with open(argv[1], "w", encoding="utf-8") as f:
            f.write("".join(p + "\n" for p, _ in ignores))
        print(f"{len(ignores)} ignore patterns written to {argv[1]}")
    elif argv == ["modules"]:
        print("\n".join(name for name, _ in modules))
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
