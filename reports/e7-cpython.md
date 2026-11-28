# OpalineOS — E7 report: CPython

As of 2026-11-28 · stage E7 · status: **in progress** (E7.1–E7.4 done, E7.5 in its final part); nothing
of E7 pushed yet (the last push was SE4, `4cbb140`)

## Summary

The official CPython 3.14.7 runs on OpalineOS, statically and dynamically linked, with the interactive
REPL on the console. Steps E7.1 to E7.4 are done. E7.5 (a subset of CPython's official test suite) is
in its final part: the kernel gained everything the suite showed was missing — complete AF_UNIX
sockets, named pipes, `/dev/shm`, `#!` scripts, `/bin/sh` — and the `cpython` test with its list of
exceptions is being finished. Everything is on the local `main`.

- **Python:** `/system/bin/python3` dynamic (`libpython3.14.so` + 50 `.so` modules) and
  `/system/bin/python3-static` as a fallback; `multiprocessing`, `ctypes`, `sqlite3`, `asyncio` and
  AF_UNIX sockets work.
- **Ported libraries:** zlib 1.4, SQLite 3.54.1 and libffi 3.8.2, with verified hashes.
- **Kernel:** dozens of new system calls, almost all requested by CPython itself; `posixtest` went from
  257 to 529 checks, all with 0 failures.

## Decisions

| Decision | Choice | Who and why |
| --- | --- | --- |
| Python version | CPython **3.14.7** | Project owner: same as the Windows Python used by the build, a year of fixes, musllinux wheels already exist |
| How to build it | Our own script `tools/ports/cpython.py`, no autoconf/make/WSL | Project owner: like `musl.py`; `pyconfig.h` generated from musl's headers and symbols |
| Standard library | `.py` + `.pyc` files in `/system/lib/python3.14` | Project owner: editable inside OpalineOS, as on Linux distributions |
| REPL | The new `_pyrepl` of 3.14, with `TERM=linux` | Builder: the console learned the Linux terminal's ANSI sequences |
| Dynamic Python | `libpython3.14.so` + modules in `lib-dynload`; `python3-static` as a fallback | E7 plan ("static → dynamic"); the fallback works even if the dynamic loader breaks |
| Library search | `/etc/ld-musl-x86_64.path` with `/lib` and `/system/lib` | Builder: works for every program and needs no `/proc` |
| zlib | 1.4 instead of 1.3.x | Builder: fixes security bugs of 1.3.2; the author's GPG signature verified |
| Disk | 512 MiB (was 128) | Builder: stdlib, CPython tests and modules; room to spare |

Decisions taken during E7.5:

| Decision | Choice | Who and why |
| --- | --- | --- |
| File names that are not valid UTF-8 | Still rejected with EINVAL (Linux accepts any bytes) | Project owner (2026-11-28): the UI, the terminal and Python always show names correctly; CPython tests that create invalid names are ignored with that reason |
| `/bin/sh` and `/usr/bin/env` | Real symbolic links to `/system/bin` | Builder: one binary, `readlink` works as on Linux; the image builder gained symlink support |
| `/dev/shm` | Directory `/tmp/.shm` mounted on `/dev/shm`, emptied at every boot | Builder: ordinary EFS3 files already give shared memory between processes |
| AF_UNIX sockets | One message queue per socket (stream, datagram and seqpacket), Linux's error rules | Builders, from Linux's code (`af_unix.c`); an unnamed sender gets address length 0, as on Linux |
| CPU time | Measured in processor cycles (TSC), 1 ns resolution | Builder: it used to advance in 100 ms steps |

## What was done

Commits, newest first. The E7.5 commits after `c0aeccc` came from parallel branches, merged into `main`.

| Step | Commit | What went in |
| --- | --- | --- |
| E7.5 | `06ac9df` | The `cpython` test runs in 3 parallel QEMU sessions, with per-module timeouts (not yet run in full) |
| E7.5 | `024de28` | CPython test list and exceptions (`tests/python/cpython_tests.txt`); `pipe2(O_NONBLOCK)`, `lseek` on `/dev/null`, 256 descriptors per process |
| E7.5 | `75d0952` | `#!` scripts in `execve`, `/bin/sh` and `/usr/bin/env`, the shell runs scripts (`sh FILE`) and accepts `;`, `&&` and `\|\|` |
| E7.5 | `ff5dcb0` | `getcwd` up to 4096 bytes (the bug was a 256-byte copy nobody read), `getrusage`, priorities (`nice`), resizable pipes, precise CPU clocks |
| E7.5 | `7d5be16` | Suite findings: `renameat` across two directories, `sched_getaffinity`, `rt_sigtimedwait`, `pyconfig.h` adjustments |
| E7.5 | `c32a0e3` | `/dev/shm`; `multiprocessing` (Pool, Queue, Lock, SharedMemory) and sockets in the smoke script |
| E7.5 | `ec01176` | `sendmsg`/`recvmsg`, descriptor passing (`SCM_RIGHTS`) and credentials, socket options with timeouts |
| E7.5 | `17a2d66` | Message queues in sockets, datagrams and seqpacket (1 MiB between processes in 3–4 ms) |
| E7.5 | `935b6b0` | AF_UNIX stream sockets: `socket`, `bind`, `listen`, `accept`, `connect` |
| E7.5 | `229b2a7` | Named pipes (`mkfifo`), socket inodes in EFS3, `mknod`, `fallocate` |
| E7.5 | `c0aeccc` | `execveat`, `times`, `waitid`, `sched_*`, `fadvise64`, `fchmodat2`. The "changed directory" seen in `test_posix` was `fexecve` failing (it uses `execveat`), not a directory bug |
| E7.5 | `5631582` | `truncate` by path, found by `test_posix` |
| E7.5 | `c4eaef2` | CPython's tests (`Lib/test`) installed on the disk |
| E7.5 | `35d4061` | Incremental kernel build (it used to recompile everything on every build) |
| E7.4 | `9da868d` | Full `ctypes` package, headers in `/system/include/python3.14`, a third-party C extension (`_opalinetest`) as a `.so` in `site-packages` |
| E7.4 | `6af93f0` | Dynamic Python: `libpython3.14.so`, 50 `.so` modules, `python3-static` fallback |
| E7.4 | `3af8708` | `statfs` and `fstatfs` (EFS3 type: "EFS3" in ASCII) |
| E7.3 | `ad3f948` | libffi 3.8.2 and `_ctypes` (callbacks working) |
| E7.3 | `34b7018` | zlib 1.4 and SQLite 3.54.1 (FTS5, math functions), `zlib` and `sqlite3` modules |
| E7.3 | `7f245fb` | `prctl` (thread name), `getsockname`/`getpeername`, `sendfile`, `copy_file_range`, `preadv`/`pwritev` (and their v2 forms), `membarrier` |
| E7.2 | `77f54fa` | `_pyrepl` REPL on the console: colors, syntax highlighting, history, Ctrl+C; the console gained ANSI cursor, erase and colors |
| E7.1 | `3a092a0` | `python` test with a smoke script; `socketpair`, `sendto`/`recvfrom`, `FIONBIO` (for asyncio); `decimal`, `xml`, `sysconfig` |
| E7.1 | `a948455` | Static CPython 3.14.7 with 71 modules, stdlib on the disk, 512 MiB disk |

No patch to CPython's source has been needed so far: the differences live in `pyconfig.h` and the
build options.

## How it was verified

Every step had a new test and a negative gate (take the fix or the module out, watch the test fail,
restore).

| Test | What it checks | Result |
| --- | --- | --- |
| `posixtest` (every boot) | The kernel's POSIX layer, dynamic and static builds: files, processes, signals, AF_UNIX sockets, named pipes, `/dev/shm`, clocks, `#!` scripts | 529 checks, 0 failures |
| `python` | Smoke script with both Pythons: threads, subprocess, signals, asyncio, hashlib, accented names, zlib/gzip/zip/tar, sqlite3 with FTS5, decimal, xml, ctypes, a C extension, `statvfs`, AF_UNIX sockets, `send_fds`, `multiprocessing` | 54 checks dynamic, 46 static |
| `repl` | QEMU types into the REPL and checks the output and the screen pixels | Passes |
| `shell`, persistence, power cut | The SE4 tests, on the 512 MiB disk | Pass |
| `cpython` (being finished) | About 40 modules of the official suite; in a first run 18 already passed whole | Pending |

Startup time (`python3 -c pass`, in QEMU without acceleration): about 0.95 s dynamic and 0.75 s static.
Full build from scratch: about 92 s; build with no changes: 24 s, almost all spent writing the 512 MiB
image.

The full suite (15 tests, VirtualBox included) has not run since E7 started: VirtualBox has not been
tested with the new 512 MiB disk.

## In progress and what is left

E7's criterion is "the Python REPL on the console; a subset of CPython's test suite passes". The first
half is done; the second is E7.5.

1. **In progress:** the `cpython` test in `vm.py`. A tracked file (`tests/python/cpython_tests.txt`)
   lists the modules and every ignored test with its reason (AF_INET networking until E11, ptys,
   `/proc`, names that are not UTF-8, C test modules that are not built); the test passes only if every
   module reports SUCCESS. `test_socket` is left out until E11 (it cannot even be imported without
   AF_INET). It now runs in 3 parallel QEMU sessions; the full run is still owed.
2. **Being fixed:** `test_subprocess` hung in `wait4` during full runs, at a moving point (a race, not
   state left by earlier tests); `test_tarfile` loops forever in `rmtree`, which suggests a directory
   cycle.
3. **Closing:** full suite with VirtualBox (512 MiB disk not yet tested there), `project.md` (E7 ✅, new
   section, decision log, a clearer sentence in section 7.3 about UTF-8 names), README with the REPL
   screenshot, project memory, commit and push when the project owner asks.

## Recorded for later

- **File locks:** `F_SETLK` always reports success (no real locks); SQLite's WAL mode was not tested.
- **`clone` flags:** `CLONE_FS`, `CLONE_FILES` and `CLONE_SIGHAND` without `CLONE_THREAD` copy instead of
  sharing; `CLONE_SIGHAND` without `CLONE_VM` does not give EINVAL; the chosen exit signal is ignored
  (always SIGCHLD).
- **Sockets:** no garbage collection for sockets passed over themselves (`SCM_RIGHTS` in a cycle) and no
  limit on descriptors in flight (`ETOOMANYREFS`); `SOCK_RAW` is not mapped to datagram.
- **Scheduler:** `nice` values are stored but the scheduler ignores them; `CLOCK_MONOTONIC` has 1 ms
  resolution.
- **`ctypes` in the static Python:** does not work (static musl has no `dlopen`); dynamic only.
- **SQLite:** loading extensions stays off.
- **Process name:** `prctl(PR_SET_NAME)` changes only the thread's name; a program executed by
  descriptor keeps its old name.
- **No `/proc`:** libffi uses the classic path for callbacks; `ctypes.util.find_library` returns `None`.
- **Shell:** has `;`, `&&` and `||`, but no pipes (`|`) or input redirection yet.
- **Named pipes:** a reader's `poll` reports POLLHUP with no writer even before any writer opened it
  (Linux only after the first one).
- **Setrlimit:** new limits are accepted and ignored; `RLIMIT_FSIZE` is not enforced.
- **From SE4:** `timer_create` (POSIX timers), SIGHUP when the terminal's session ends.
