# OpalineOS — the shell's help and the system version

As of 2026-12-06 · after E8.3 · kernel 0.8.0-e8.3 · status: **done**, on `main`

## Summary

The project owner asked two questions: does `help` list every command the shell can run, and is `0.7.0-e7` the
right version? Neither answer was a clean yes:

- **`help`** listed the built-in commands in two dense columns. It left out:
  - the built-in `exec`, plus `sh -c LINE` and `sh FILE`;
  - the `;`, `&&` and `||` operators, the quotes and `\`;
  - every installed program, except two examples (`hello`, `posixtest rawkeys`).
- **The version:** `0.7.0-e7` matched the only convention in the repository, the last stage finished, since
  E8 was still going on. But `uname()` answered `0.6.2-se2`, a string left from stage SE2, so Python's
  `os.uname().release` and `platform.release()` were wrong.

The owner asked for a complete help that is easier to read, and for the version to change with every sub-stage.
The VirtualBox VM's disk was then rebuilt.

## What changed

### `help` — `programs/sh/sh.c`

- **Six topics**, each with a yellow title and a blank line before and after it:
  - files and folders;
  - variables;
  - running programs;
  - installed programs (and the test programs);
  - writing command lines;
  - keys.
- **One command per line.** The command is in bright cyan and its arguments in cyan. Every description starts in
  the same column (28).
- **A program is listed only if it is installed** (`access(path, X_OK)`).
- **Paging.** The console keeps no lines that scroll off the top, and the whole help is about 70 lines. So on a
  terminal it stops at each screenful, with `-- Enter: more   q: stop --` in reverse video:
  - the prompt line is erased afterwards;
  - Ctrl+C also stops it;
  - pages break between topics; a topic is split only if it is longer than a whole page.
- **`help TOPIC...`** prints only those topics. An unknown topic prints "help: no such topic" and the list of
  topics, with exit code 1.
- **No colors or paging when the output is not a terminal**, so `help > FILE` is plain text.
- **The heading** shows the version, read from `uname()`.

### The version — `kernel/include/opaline/version.h`, `kernel/main.c`, `kernel/proc/syscalls.c`

- `OPALINE_VERSION` moved from `main.c` to its own header. The header comment holds the rule.
- `sys_uname` uses `OPALINE_VERSION` for the release field.
- **The rule** (the owner's decision, `project.md` 5.2): every stage and every sub-stage changes the version
  when it is done.
  - The format is `MAJOR.MINOR.0-eSTAGE[.SUB]`. MINOR is the stage being worked on, and the suffix names the
    last stage or sub-stage finished.
  - Examples: `0.7.0-e7` when E7 was done, `0.8.0-e8.3` now, `0.8.0-e8` when E8 is done, `0.9.0-e9.1` after
    E9.1.
  - A fix sub-stage of an earlier stage done later names itself: E7.13 done during E8 is `0.8.0-e7.13`.
- **Now:** `0.8.0-e8.3`.

## Verification

In QEMU, with the image built from this change:

- **Screenshots:**
  - the first page ends at the end of "Running programs";
  - the second page goes from "Installed programs" to "Writing command lines";
  - the rest follows, ending with the list of topics;
  - `help keys lines` prints those two topics.
- **Serial log:**
  - `help > /tmp/h.txt ; cat /tmp/h.txt` has no escape codes and no form feeds;
  - `help nosuch ; echo code=$?` gives the error and `code=1`;
  - `python3 -c 'import os; print(os.uname().release)'` prints `0.8.0-e8.3`.
- **Tests:** `qemu/fast-boot`, `qemu/tty-echo`, `qemu/shell` and `qemu/layouts` pass. The boot tests look for
  " ready.", not for a version.
- **VirtualBox:** `build/opaline.img` was rebuilt for the VM, and `vbox/fast-boot` passed.

Nothing pins the help's looks automatically; the screenshots are the check. The full suite was not run: the
change touches only the help, `uname`'s release string and where the version is defined.

## Open points

- The built-in `env` hides `/system/bin/env`. So `env NAME=VALUE PROGRAM` typed in the shell prints the
  environment instead of running PROGRAM. Scripts with `#!/usr/bin/env` are not affected. This is shell work
  for E7.13.
