# OpalineOS — E7 report: CPython

As of 2026-11-28 · stage E7 · status: **done** (E7.1–E7.5); kernel 0.7.0-e7; pushed to GitHub on
2026-11-28 (`c2652f8`)

## Summary

The official CPython 3.14.7 runs on OpalineOS, statically and dynamically linked, with the interactive
REPL on the console. E7's criterion ("the Python REPL on the console; a subset of CPython's test suite
passes") is met: **41 modules of CPython's official test suite pass**, each skipped test listed under
its reason. The kernel gained everything the suite showed was missing — complete AF_UNIX sockets, named
pipes, `/dev/shm`, `#!` scripts, `/bin/sh` — and private file mappings now share the page cache, which
made starting Python almost 6 times faster. Everything is on `main`, pushed.

- **Python:** `/system/bin/python3` dynamic (`libpython3.14.so` + 50 `.so` modules) and
  `/system/bin/python3-static` as a fallback; `multiprocessing`, `ctypes`, `sqlite3`, `asyncio` and
  AF_UNIX sockets work.
- **Ported libraries:** zlib 1.4, SQLite 3.54.1 and libffi 3.8.2, with verified hashes.
- **Kernel:** dozens of new system calls, almost all requested by CPython itself; `posixtest` went from
  257 to 555 checks, all with 0 failures.
- **Speed:** `python3 -c pass` from 1.26 s to 0.22 s (QEMU without acceleration).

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
| E7 | (closing commit) | Docs, README with the REPL screenshot, kernel 0.7.0-e7 |
| E7.5 | `0321131` (`39076a4`, `8e389ce`, `ff6aa7d`) | Private file mappings share the file's page cache: a cache page is mapped read-only and copied on the first write; a page not yet written follows the file, as on Linux; `write()` and truncation update the cache under its lock (through a kernel buffer, never touching user memory under the lock); a shared mapping is synced when its last user unmaps it; a write or truncate that raced the cache's creation is repeated under the lock. 26 new `posixtest` checks |
| E7.5 | `ceab272` | Five `multiprocessing` tests that need AF_INET ignored |
| E7.5 | `160fc75` | `test_subprocess`: tests that need AF_INET or a `sleep` command ignored; budget 450 s |
| E7.5 | `460e81c` | `test_tarfile` budget 450 s (it takes about 411 s alone) |
| E7.5 | `4f11871` (`f7297b7`) | `PATH_MAX` 1024 → 4096, as on Linux (a 3.8 KB path in `test_tarfile` got ENAMETOOLONG); path buffers moved off the kernel stack. The `rmtree` "loop" was no loop: with the old 64-descriptor limit `rmtree` fell back to a slow walk of a 126-deep tree and ran past the timeout (fixed by 256 descriptors, `024de28`) |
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
| `posixtest` (every boot) | The kernel's POSIX layer, dynamic and static builds: files, processes, signals, AF_UNIX sockets, named pipes, `/dev/shm`, clocks, `#!` scripts, `PATH_MAX`, private file mappings over the page cache | 555 checks, 0 failures |
| `python` | Smoke script with both Pythons: threads, subprocess, signals, asyncio, hashlib, accented names, zlib/gzip/zip/tar, sqlite3 with FTS5, decimal, xml, ctypes, a C extension, `statvfs`, AF_UNIX sockets, `send_fds`, `multiprocessing` | 54 checks dynamic, 46 static |
| `repl` | QEMU types into the REPL and checks the output and the screen pixels | Passes |
| `shell`, persistence, power cut | The SE4 tests, on the 512 MiB disk | Pass |
| `cpython` | 41 modules of the official suite in 3 parallel QEMU sessions, each in its own `python3 -m test` | All 41 `SUCCESS` |

**Full suite** (`python tools/vm.py test`, 2026-11-28, after the page-cache merge `0321131`): **18 tests,
all `TEST_OK`** — boot on VirtualBox (512 MiB disk) and QEMU, the 9 exception tests, terminal echo,
shell, persistence, power cut, `python`, `repl` and `cpython` (wall clock 2804 s; the whole suite about
90 minutes).

The `cpython` run, module by module. "Before" is the first full run (2026-11-28, before the page-cache
change; same three parallel machines on the same host):

| Module | Run | Skipped | Ignore patterns | Time | Before the page-cache change |
| --- | ---: | ---: | ---: | ---: | ---: |
| `test_os` | 359 | 85 | 3 | 70 s | 477 s |
| `test_posix` | 178 | 43 | 1 | 42 s | 149 s |
| `test_signal` | 55 | 14 | 2 | 44 s | 83 s |
| `test_threading` | 227 | 11 | 1 | 126 s | 306 s |
| `test_thread` | 35 | 0 | 0 | 14 s | 17 s |
| `test_subprocess` | 350 | 54 | 2 | 288 s | 1256 s |
| `test_select` | 6 | 0 | 0 | 19 s | 24 s |
| `test_selectors` | 121 | 65 | 0 | 26 s | 33 s |
| `test_fcntl` | 12 | 5 | 0 | 22 s | 26 s |
| `test_time` | 64 | 14 | 0 | 17 s | 16 s |
| `test_fileio` | 99 | 3 | 0 | 12 s | 14 s |
| `test_file` | 36 | 0 | 0 | 12 s | 18 s |
| `test_shutil` | 224 | 61 | 0 | 44 s | 109 s |
| `test_tempfile` | 118 | 8 | 0 | 32 s | 71 s |
| `test_glob` | 24 | 2 | 0 | 28 s | 37 s |
| `test_pathlib` | 1,369 | 403 | 0 | 130 s | 227 s |
| `test_stat` | 22 | 4 | 0 | 11 s | 10 s |
| `test_mmap` | 51 | 10 | 0 | 14 s | 22 s |
| `test_asyncio.test_events` | 165 | 24 | 17 | 69 s | 107 s |
| `test_asyncio.test_tasks` | 1,052 | 1 | 0 | 141 s | 237 s |
| `test_asyncio.test_unix_events` | 77 | 0 | 3 | 17 s | 26 s |
| `test_json` | 225 | 3 | 0 | 181 s | 741 s |
| `test_re` | 165 | 4 | 0 | 44 s | 66 s |
| `test_str` | 139 | 9 | 0 | 124 s | 165 s |
| `test_datetime` | 1,106 | 66 | 0 | 66 s | 147 s |
| `test_zlib` | 76 | 2 | 0 | 16 s | 19 s |
| `test_gzip` | 75 | 0 | 0 | 44 s | 93 s |
| `test_zipfile` | 380 | 102 | 0 | 121 s | 206 s |
| `test_tarfile` | 756 | 310 | 0 | 2088 s | 1137 s |
| `test_sqlite3` | 509 | 10 | 1 | 23 s | 22 s |
| `test_ctypes` | 312 | 58 | 3 | 27 s | 28 s |
| `test_decimal` | 733 | 8 | 0 | 142 s | 165 s |
| `test_struct` | 44 | 2 | 0 | 46 s | 87 s |
| `test_math` | 89 | 3 | 0 | 68 s | 80 s |
| `test_pickle` | 1,008 | 57 | 0 | 400 s | 407 s |
| `test_hashlib` | 82 | 16 | 0 | 15 s | 21 s |
| `test_resource` | 12 | 0 | 1 | 24 s | 12 s |
| `test_grp` | 3 | 0 | 0 | 10 s | 12 s |
| `test_pwd` | 3 | 0 | 0 | 13 s | 11 s |
| `test_termios` | 3 | 0 | 1 | 11 s | 9 s |
| `test_multiprocessing_fork.test_processes` | 155 | 9 | 5 | 152 s | 312 s |

`test_tarfile` is the exception in this table, and it is the host, not the kernel. Run alone on the same
commit it took 410 s and 444 s on a quiet host, and 1385 s, 1909 s and 1995 s while other programs
were busy on the same 4-core machine (QEMU without acceleration slows down several times over under
load). A clean build gave the same spread, so the build is not the cause either. The fair comparison ran
the old kernel (`ceab272`) and the new one (`0321131`) side by side at the same time, with
`python3 -m unittest --durations`: 385 s of test time on the old kernel against 345 s on the new, with
the same slowest tests on both (the 28 `NoneInfoExtractTests_*` extract tests at 7–10 s each). Its
budget was raised to 600 s so that a loaded host stays inside the harness's limit.

Startup time (`python3 -c pass`, QEMU without acceleration, host loaded with three other QEMUs): 1.26 s
before the page-cache change, 0.22 s after. Full build from scratch: about 92 s; build with no changes:
24 s, almost all spent writing the 512 MiB image.

## Closing

E7's criterion — "the Python REPL on the console; a subset of CPython's test suite passes" — is met.
The list of modules and every ignored test, each under its reason, is
[`tests/python/cpython_tests.txt`](../tests/python/cpython_tests.txt): 41 modules, 40 ignore patterns
(AF_INET networking until E11, pseudo-terminals, names that are not UTF-8, C test modules that are not
built, no C compiler, no `sleep` command, and two known bugs: no-op file locks and an ignored
`setrlimit`). `test_socket` is left out until E11 (it cannot even be imported without AF_INET).

What the first full run had flagged turned out not to be kernel hangs: the `test_subprocess` "hang" was
the module's own timeout on tests that need AF_INET or a `sleep` command, and `test_tarfile`'s endless
`rmtree` was a slow fallback walk caused by the old 64-descriptor limit. Both are resolved (ignores with
reasons, 256 descriptors, larger budgets), and `test_tarfile` also found `PATH_MAX` at 1024 (fixed).

Known and not fixed in the page-cache work (all older than it): `read()` overlays the cache without
its lock; `O_APPEND` is not atomic; a user fault in the direct write path while holding the file
system's lock could deadlock (these two fixed in E7.14: [`e7.14-vfs.md`](e7.14-vfs.md)); the fallback when the cache cannot give a page has no test. Next speed
target: each `execve` reads and copies all 782 KB of `ld-musl` (`kernel/proc/elf.c`).

## Recorded for later

- **File locks:** `F_SETLK` always reports success (no real locks); SQLite's WAL mode was not tested.
- **`clone` flags:** `CLONE_FS`, `CLONE_FILES` and `CLONE_SIGHAND` without `CLONE_THREAD` copy instead of
  sharing; `CLONE_SIGHAND` without `CLONE_VM` does not give EINVAL; the chosen exit signal is ignored
  (always SIGCHLD).
- **Sockets:** `SOCK_RAW` is not mapped to datagram. (The garbage collection of sockets passed over
  themselves and the limit on descriptors in flight, `ETOOMANYREFS`, came in E7.12:
  [`e7.12-sockets.md`](e7.12-sockets.md).)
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
