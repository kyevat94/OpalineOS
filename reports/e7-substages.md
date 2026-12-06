# OpalineOS — E7 sub-stages

As of 2026-12-05 · kernel 0.7.0-e7 · E7 closed on 2026-11-28; its sub-stages continue with the fixes of the code review · E8 started on 2026-12-05, before E7.13, E7.15, E7.17, E7.18 and E7.19 (four E7.17 findings moved into E8.1, fixed there on 2026-12-05: [`e8.1-input.md`](e8.1-input.md))

One page about every sub-stage of E7: what it delivered, how it was verified, and what is left. The
details are in each sub-stage's own report, and the dates and commits of every change in
[`../history.md`](../history.md).

**Rule: every sub-stage updates this file in its own commit** — its row in "Status", a section under
"Fix sub-stages", the numbers in "Progress", "Open points" when it opens or closes one, and the date
above.

## Status

| Sub-stage | What | Status | Date | Commits | Report |
|---|---|---|---|---|---|
| E7.1 | Static CPython 3.14.7 | done | 2026-11-27 | `a948455`, `3a092a0` | [`e7-cpython.md`](e7-cpython.md) |
| E7.2 | Python REPL on the console | done | 2026-11-27 | `77f54fa` | [`e7-cpython.md`](e7-cpython.md) |
| E7.3 | zlib, SQLite, libffi | done | 2026-11-27 | `7f245fb`, `34b7018`, `ad3f948` | [`e7-cpython.md`](e7-cpython.md) |
| E7.4 | Dynamic Python, `ctypes`, C extensions | done | 2026-11-27 | `3af8708`, `6af93f0`, `9da868d` | [`e7-cpython.md`](e7-cpython.md) |
| E7.5 | CPython's official test suite | done | 2026-11-28 | `35d4061` … `0321131`, closing `c2652f8` | [`e7-cpython.md`](e7-cpython.md) |
| Fast boot | Self-tests only on request | done | 2026-11-29, 2026-11-30 | `3afa0c0`, `8d535f2` | [`e7-fast-boot.md`](e7-fast-boot.md) |
| E7.6 | Signal return | done | 2026-11-30 | `9f975ba`, `85a8a16` | [`e7.6-sigreturn.md`](e7.6-sigreturn.md) |
| E7.7 | `mm_write` and page protection | done | 2026-11-30 | `38b79ec` | [`e7.7-mm-write.md`](e7.7-mm-write.md) |
| E7.8 | References to kernel objects | done (3.F2 and 5.2 open) | 2026-11-30 | `0f1bea4` | [`e7.8-references.md`](e7.8-references.md) |
| E7.9 | EFS3: size limits | done | 2026-12-01 | `39194f5` | [`e7.9-efs3-limits.md`](e7.9-efs3-limits.md) |
| E7.10 | Sleeping with interrupts off | done | 2026-12-02 | `bad35dd` | [`e7.10-irq-sleep.md`](e7.10-irq-sleep.md) |
| E7.11 | EFS3 journal and errors | done | 2026-12-03 | `3b00153` | [`e7.11-journal.md`](e7.11-journal.md) |
| `posixtest` in the shell | Test fix: `posixtest` typed in the shell | done | 2026-12-03 | `3765ccf` | [`e7-posixtest-shell.md`](e7-posixtest-shell.md) |
| E7.12 | Sockets | done | 2026-12-04 | `a1dafba` | [`e7.12-sockets.md`](e7.12-sockets.md) |
| E7.13 | Shell | pending | | | |
| E7.14 | VFS | done | 2026-12-05 | `188eb72`, `46b9404`, `8afbecf`, `31d7270`, `a4214da`, docs | [`e7.14-vfs.md`](e7.14-vfs.md) |
| E7.15 | Processes and signals | pending | | | |
| E7.16 | Memory | done | 2026-12-05 | `bdc2fff` | [`e7.16-memory.md`](e7.16-memory.md) |
| E7.17 | Drivers and hardware | pending | | | |
| E7.18 | Console and terminal | pending | | | |
| E7.19 | Build and tests | pending | | | |

## Progress

- Building CPython (E7.1 to E7.5): **5 of 5** done.
- Fixing the review (E7.6 to E7.19, plus the fast boot): **10 of 15** done.
- Review bugs: the Opus verification left **120** (75 confirmed, 30 partly right, 15 the first review
  missed). **43** are fixed (5.8, 5 Missed 2, 3.F12, 3.F10, M5.1, 5.4, 3.F15, 4.6, M4.2, 7.1, M7.2, 7.9,
  7.12, M7.1, 2.9, 9.2, M5.3, 6.1, 7.10, 7.2, 7.3, 7.11, 7.5, 7.6, 5.3, 8.1, 8.2, 3.F4, 3.F7, 3.F9, 3.F13, 3.F5, 3.F6, 6.4, 6.2, 6.3, 6.5, 6.10, 6.11,
  6.12, 6.13 and M6.1, and in E8.1 8.6, 2.7, 2.8 and 2.10), **75** are in a pending sub-stage, and **2** are open, for the project owner to decide (3.F2 and 5.2).

| | SE4 (before E7) | E7.5 | Fast boot | E7.6 | E7.6 follow-up | E7.7 | E7.8 | E7.9 | E7.10 | E7.11 | `posixtest` in the shell | E7.12 | E7.16 | E7.14 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| `posixtest` checks | 257 | 555 | 555 | 559 | 566 | 586 | 613 | 628 | 631 | 631 | 631 at boot, 629 typed in the shell | 640 at boot, 638 typed in the shell | **640** at boot (unchanged) | **655** at boot (0 failures typed in the shell) |
| Tests in the full suite | 15 | 18 | 18, then 20 | 20 | 20 | 20 | 20 | 20 | 21 | 21 | 21 | 21 | **21** | **21** |
| Last full suite | 15 of 15 | 18 of 18 | 18 of 18 | 17 of 20; the 3 that timed out passed when repeated | 20 of 20, single run | 20 of 20, single run | 20 of 20, single run | 20 of 20, single run (the second; the first lost `test_tarfile` to its limit) | 21 of 21, single run | 21 of 21, single run | 21 of 21, single run | 20 of 21, joint run with E7.16 and E7.14; `powercut` passed alone | **20 of 21**, joint run | **20 of 21**, joint run |
| CPython modules passing | — | 41 | 41 | 41, on the repeat | 41 | 41 | 41 | 41 | 41 | 41 | 41 | 41 | **41** | **41** |
| Start of the shell (QEMU) | — | about 51 s | about 4 s | about 4 s | about 4 s | about 4 s | about 4 s | about 4 s | about 4 s | about 4 s | about 4 s | about 4 s | about 4 s | about 4 s |

The shell's start was measured when the fast boot was made; later columns assume it, and the `fast-boot`
tests check that a normal boot runs no self-tests.

## Building CPython (E7.1 to E7.5)

Full report: [`e7-cpython.md`](e7-cpython.md). Started on 2026-11-27, after SE4.

### E7.1 — static CPython

- CPython 3.14.7 built by our own script (`tools/ports/cpython.py`), with 71 modules and no patch to
  CPython's source. The standard library went to `/system/lib/python3.14`, and the disk from 128 to
  512 MiB.
- Kernel: `socketpair`, `sendto`/`recvfrom`, `FIONBIO`, for asyncio.
- Verified by the new `python` test (a smoke script run inside the system).

### E7.2 — REPL

- CPython's new `_pyrepl` on the console, with colors, syntax highlighting, history and Ctrl+C. The
  console learned the Linux terminal's ANSI codes.
- Verified by the `repl` test, which types in QEMU and checks the output and the screen's pixels.

### E7.3 — ported libraries

- zlib 1.4, SQLite 3.54.1 (FTS5) and libffi 3.8.2, with `zlib`, `sqlite3` and `_ctypes`.
- Kernel: `prctl`, `getsockname`/`getpeername`, `sendfile`, `copy_file_range`, `preadv2`/`pwritev2`,
  `membarrier`.

### E7.4 — dynamic Python

- `libpython3.14.so` and 50 modules as `.so`, with `python3-static` as a fallback; the full `ctypes`
  package, the headers, and a third-party C extension.
- Kernel: `statfs` and `fstatfs`.

### E7.5 — CPython's test suite

- 41 modules of the official suite pass, in three parallel QEMU sessions; 40 ignore patterns, each under
  its reason ([`../tests/python/cpython_tests.txt`](../tests/python/cpython_tests.txt)).
- Kernel, all found by the suite: complete AF_UNIX sockets, named pipes, `/dev/shm`, `#!` scripts,
  `/bin/sh`, `execveat`, `waitid`, `getrusage`, `rt_sigtimedwait`, `fallocate`, precise CPU clocks,
  256 descriptors, `PATH_MAX` 4096.
- Private file mappings share the page cache: `python3 -c pass` from 1.26 s to 0.22 s.
- Project owner's decision: file names must be valid UTF-8.

## Between the two blocks — the code review

2026-11-28. Ten Haiku analysts read everything from E0 to E7.5; then eight Opus reviewers re-checked
each of the 134 findings ([`code-review-2026-11-28.md`](code-review-2026-11-28.md)). The project owner
decided to fix them as sub-stages of E7, **trusting only the Opus verdicts**, one sub-stage per
conversation, each one chosen by the owner, each fix with a test that fails without it.

## Fix sub-stages

### Fast boot — self-tests only on request (2026-11-29)

- **Problem:** every boot ran all the self-tests, so opening the system meant waiting about 51 s in QEMU.
- **Now:** they run only with `selftest` on the boot command line, which the automated tests pass. A
  normal boot reaches the shell in about 4 s.
- **Negative gates:** with the `vm.py` change set aside the QEMU boot test fails (30 markers missing);
  with the self-tests forced on, `qemu/fast-boot` fails.
- **Corrected on 2026-11-30:** the report claimed a fresh build that was incremental, the kernel side had
  no test, and the normal boot had not been tried in VirtualBox. The `fast-boot` tests and a clean build
  came from that.

### E7.6 — signal return (2026-11-30)

- **Findings:** 5.8 and 5 Missed 2, both rated high.
- **Problem:** `rt_sigreturn` checked RIP and `fpstate` in user memory and then read them again. Another
  thread could swap them in between: a kernel panic, or kernel memory in the XMM registers, from any
  unprivileged program.
- **Fix:** the frame is copied once, and only the copy is checked and used.
- **Negative gate (QEMU):** without the fix both races show the bug, in 73 ms and 167 ms. 4 new checks.
- **Full suite:** 17 of 20 on a host at 100% CPU; the three that timed out passed when repeated, with the
  same limits.

#### Follow-up — a signal handler outside user space

- **Finding:** not in the review; found while testing E7.6. One `sigaction` and one `kill` panicked the
  kernel, because IRETQ loaded a non-canonical RIP.
- **Fix:** `setup_frame` refuses a handler at or above `USER_TOP`, and the process ends with SIGSEGV.
  Unlike on Linux, that SIGSEGV cannot be caught.
- **Negative gates:** without the fix VirtualBox panics and QEMU fails three checks; with `mm_map`
  loosened, QEMU fails the check that protects SYSRET. 7 new checks.
- **Not proven by a test:** the panic on the interrupt and exception exits (VirtualBox stops at the first
  case), and that `mremap`, `brk`, ELF segments and `mmap` without an address stay below the top of user
  space (read in the code).
- **Full suite:** 20 of 20 in a single run.

### E7.7 — `mm_write` and page protection (2026-11-30)

- **Findings:** 3.F12, rated high, and 3.F10, rated low.
- **Problem:** `clone(CLONE_CHILD_SETTID)` wrote the child's id without looking at the area's protection:
  an unprivileged program could change a file it had opened read-only, in the page cache and on the disk.
  `mm_map` accepted a writable shared mapping of a file without write permission.
- **Fix:** `mm_write` writes only where the program could, checking the whole range first; the ELF loader
  alone may ignore the protection. As on Linux, the fork works without the id. `mm_map` returns `EACCES`.
- **Negative gates (QEMU and VirtualBox):** without the `mm_write` fix 10 checks fail, among them the file
  on the disk; without the `mm_map` fix the new kernel self-test fails. Three more in QEMU only. 20 new
  checks in `posixtest`.
- **Not proven by a test:** the static `posixtest` without the fix (the kernel stops at the dynamic one).
- **Full suite:** 20 of 20 in a single run.

### E7.8 — references to kernel objects (2026-11-30)

- **Findings:** M5.1, rated high, 3.F15 and 5.4, medium, 4.6 and M4.2, low.
- **Problem:** calls used open files, sockets, the current directory and processes without a reference;
  another thread's `close()` freed them while the call slept or was preempted. Two threads and a pipe
  panicked the kernel, and `mmap` could map another file.
- **Fix:** every lookup gives a reference, dropped on every way out; `poll` and `select` keep their files
  while they wait, as on Linux; a process enters the list together with its first thread. The same pattern
  was fixed in `fork`, `spawn`, `wait4`, `getppid`, `tgkill` and signal sending.
- **Negative gates (QEMU and VirtualBox):** the old code panics or fails for every blocking call tested;
  with yields at the racy points it uses freed files, processes and children. In QEMU, sabotages of the
  new code are caught by the leak checks. 27 new checks in `posixtest`.
- **Not proven by a test:** `send`, `tgkill`, `getppid`, `wait4`, `process_notify_parent` and `spawn` (by
  reading); two of the race windows were not seen failing in VirtualBox.
- **Not done:** 3.F2 and 5.2 (see "Open points").
- **Full suite:** 20 of 20 in a single run.

### E7.9 — EFS3 size limits (2026-12-01)

- **Findings:** 7.1, rated high, M7.2, 7.9, 7.12 and M7.1, low.
- **Problem:** a file maps at most 4,299,210,752 bytes, but `ftruncate` accepted any size; cutting or
  deleting the file afterwards read past a block in the kernel (a panic from any program with `1 << 62`).
  Crafted images: `readdir` copied a name from beyond its record, the superblock's areas were not checked,
  a journal transaction could list more blocks than its descriptor holds and write anywhere. `pwrite`
  answered `ENOSPC` for `EFBIG` and `EIO`.
- **Fix:** `EFBIG` from the limit on in every way a size is set, as on Linux, and files left bigger on a
  disk are seen as ending at it; `record_ok`, `super_ok` (also after a replay) and the journal's block list
  checked; `EIO` after a disk error. `tools/efs3.py` follows the same rules.
- **Negative gates (QEMU and VirtualBox):** 35, each failing as it should; the old kernel panics, from
  `posixtest` and from `rm` on a real disk image. 15 new checks in `posixtest` and an EFS3 kernel self-test
  on a disk in memory.
- **Not proven by a test:** the out-of-bounds reads of 7.9 and M7.1 themselves (their causes are seen).
- **Full suite:** 20 of 20 in a single run on the final code, the second. The first was 19 of 20: `test_tarfile`
  did not end in 2700 s, every other test passed. Alone, back to back on the same host, it took 1980 s on E7.9
  and 2005 s on E7.8; the cause of the first run's miss is not known.

### E7.10 — sleeping with interrupts off (2026-12-02)

- **Findings:** 2.9, 9.2 and M5.3, all rated medium.
- **Problem:** `TCSETS` copied the program's settings under the console lock and `getrandom` wrote up to
  32 MiB under its own lock, both with interrupts off. Another thread's `munmap` in between made the copy
  fault there, and `kernel_user_fault` served it, taking a mutex that can sleep: the machine could hang. Short
  of that, any program could set the terminal to all zeros, and a big `getrandom` stopped the machine (16 s
  for 8 MiB in VirtualBox).
- **Fix:** both copies happen with the lock released; a `TCSETS` whose copy faulted leaves the terminal alone;
  a fault on user memory with interrupts off is not served but panics, naming the cause (an oops on Linux). The
  whole kernel was searched for the pattern: these were the only two.
- **Negative gates (QEMU and VirtualBox):** with yields at the racy points, the old copies end in the new panic,
  and without the look at `exiting` the terminal is zeroed; without the `getrandom` fix the other thread never
  runs during the call; without the guard the new `irq-fault` boot test fails. The old kernel fails the new
  checks without any yield too. 3 new checks in `posixtest` and the `irq-fault` test (21 in the suite).
- **Not proven by a test:** the hang itself (it needs a third thread at the right moment; read in the code).
- **Full suite:** 21 of 21 in a single run on the final code (1 h 41 min).

### E7.11 — the EFS3 journal and errors (2026-12-03)

- **Findings:** 6.1, rated medium, 7.10, 7.2, 7.3, 7.11, 7.5 and 7.6, low; and two open points of E7.9.
- **Problem:** a commit and the replay at mount never looked at what the disk answered: a failed write or flush
  still marked the transaction done (so it was never repaired) and the call returned 0; a journal that could not
  be read was taken for an empty one. An operation that failed after staging changes committed them (a full
  directory kept an indirect block allocated for nothing; a rename could move half). A cut zeroed the tail of its
  last block on the disk before its transaction. Block numbers read from the disk were used as they were: a
  crafted image made a write overwrite the inode bitmap, a deletion free the journal's blocks, and `alloc_block`
  panic. Creating a file answered `ENOSPC` after a read error.
- **Fix:** an operation that fails, or meets a failed read, drops its whole transaction, and a read error wins
  as `EIO`. A disk error at a commit drops the transaction (before its commit block) or keeps it for the next
  mount, never marked done; the file system then refuses changes until mounted again, like `errors=remount-ro`.
  A replay that cannot finish fails the mount. The cut's tail goes through the journal. Freed blocks are never
  freed at once: no memory for the list is `ENOMEM`. Block numbers outside the data area are never read,
  written or freed (`EIO`); a bitmap handing out metadata gives `EIO`. Found here too: a new block whose zeroing
  failed was used with its old content (a write reached the root directory), and an unreadable indirect block
  read as a hole.
- **Negative gates (QEMU and VirtualBox):** 20, each failing as it should, with the same message in both: the old `efs3.c` reports
  a commit error as success; each check set aside alone lets its case through (a block lost, the inode bitmap
  overwritten, metadata freed, a panic, a cut seen on the disk before its commit). No new `posixtest` check.
- **Not proven by a test:** the disk errors are simulated in memory (no real AHCI failure); 7.6's reuse was
  unreachable and is pinned only as a rule; the `ENOMEM` of the replay, and version 1 images, by reading.
  `posixtest` is unchanged (631): none of this can be caused from a program.
- **Full suite:** 21 of 21 in a single run on the final code (about 1 h 45 min, nothing else running; 41 CPython modules pass, `test_tarfile` 2164 s; `powercut` 1719 s).

### `posixtest` typed in the shell (2026-12-03)

- **Problem:** the project owner typed `posixtest` in the shell (VirtualBox) and got 18 failures. Not kernel
  bugs: the test assumed it ran as at boot. 17 checks run the program again through `argv[0]`, which the shell
  passes as the bare name `posixtest` (`ENOENT`); 1 check needs `posixtest` to lead its session, and under the
  shell it does not (`EPERM`, as on Linux), after a check that took the shell's terminal away.
- **Fix (test only):** the program's own path comes from `AT_EXECFN`, made absolute; the two terminal
  takeover checks run only in a session leader (at boot) and say so otherwise. Typed in the shell: 629 checks,
  0 failures; at boot: 631, as before.
- **Negative gates (QEMU):** the suite's `shell` test now types `posixtest`; without the path fix it fails
  with 17 failures, without the session-leader guard with 1.
- **Full suite:** 21 of 21 in a single run on the final code (about 1 h 44 min, nothing else running; 41 CPython modules pass, `test_tarfile` 2203 s, `powercut` 1608 s, `shell` 96 s with `posixtest`); the `kernel/`, `tests/` and `tools/` diff was the same before and after.

### E7.12 — sockets: address lengths and descriptors in flight (2026-12-04)

- **Findings:** 5.3, rated medium (latent critical), 8.1, medium, and 8.2, low.
- **Problem:** `get_sockaddr` checked the low 32 bits of an address length but checked and copied all 64 into a
  133-byte stack buffer (a latent kernel stack overflow, stopped today by `user_ok`; `bind` with `2^32 + n`
  failed with `EFAULT` where Linux binds). Sockets passed over themselves or in a cycle with `SCM_RIGHTS` were
  never freed (no collector), with their queues and every file in them. Descriptors in flight were neither
  counted nor limited, and each message held a 2 KiB array.
- **Fix:** the length is an `int` for the check and the copy, and `sendto` with an `int` length 0 sends to the
  peer. Descriptors in flight are counted per socket and per user; a non-root user over `RLIMIT_NOFILE` (256)
  gets `ETOOMANYREFS`, as Linux's `too_many_unix_fds`; the array holds only what was sent. `unix_gc`, Linux's
  collector algorithm (until 6.9), runs at the release of any socket while some are in flight and frees the
  queues of sockets that only unreachable queues hold, a listener's pending connections included.
- **Negative gates (QEMU and VirtualBox):** 8, each failing its own check in both: the 64-bit length
  (`EFAULT`), `sendto` with an `int` 0, no collection, no marking from reachable sockets, no scan of pending
  connections, every socket in flight a candidate, no limit, and a user count that never goes down. 9 new
  `posixtest` checks (640).
- **Not proven by a test:** the 16000-socket trigger, the smaller arrays, and a long collection's time with
  interrupts off (no E8-like load was run); read in the code.
- **Full suite:** 20 of 21 in the joint run (`powercut` lost E7.10's getrandom timing check on a loaded host; it passed alone right after). Before that, two runs here failed only on time limits and timing checks on a host at 100% CPU (19 of 21, then 17 of 21; `test_tarfile` past 2700 s in both); no socket check failed.

### E7.16 — memory: page runs, the page cache, stacks and the heap (2026-12-05)

- **Findings:** 3.F4 and 3.F7, rated medium, 3.F9, 3.F13, 3.F5 and 3.F6, low.
- **Problem:** runs of pages were searched bit by bit from page 0 with interrupts off; a file's page cache grew
  its index to any offset a mapping touched (1 TiB past the end asked for 2 GiB); `msync` and the last shared
  `munmap` wrote back every cached page, read or written, `msync` under `mm->lock`; freed kernel stack ranges
  were never reused; a size near 2^64 wrapped to a one-page block; a freed object came back at the next
  allocation of its class, so a stale double free freed a live object unseen.
- **Fix:** next fit from where the last run ended, whole bitmap words at a time; the cache's index stops at the
  file's size (a page past the end is a private zero page; Linux sends `SIGBUS`); a file's shared pages are
  mapped read-only until written and only dirty pages are written back (the marks stay until the last shared
  mapping goes: no reverse map), `msync` without `mm->lock`; freed stack ranges go on a list and are reused;
  `kmalloc` gives `NULL` for a size that would wrap; freed small objects wait in a quarantine of 64.
- **Negative gates (QEMU):** 6, each failing its own new boot self-test (memory: next fit, sizes, quarantine,
  stacks; user space: the page cache's writes and its index). No new `posixtest` check (640).
- **Not proven by a test:** how long a run search keeps interrupts off; several address spaces writing one shared
  file; `msync` racing a fault in another thread; large blocks are not quarantined.
- **Full suite:** 20 of 21 in the joint run (`powercut` lost E7.10's getrandom timing check on a loaded host; it passed alone right after). `qemu/boot` and `vbox/boot` pass on
  the final code (one earlier QEMU run lost E7.10's getrandom timing check, as in E7.12; the next passed).

### E7.14 — the VFS: offsets, appends, mount points, pipes, names (2026-12-05)

- **Findings:** 6.4, rated medium, and 6.2, 6.3, 6.5, 6.10, 6.11, 6.12, 6.13 and M6.1, low; and the open point of
  E7.10 placed here (EFS3's copies under its mutex).
- **Problem:** a file's offset and `O_APPEND` were read, used and moved with no lock across them: threads writing
  through one open file, and processes appending through their own opens, overwrote each other's data. `..` of
  `/dev/shm` was `ENOENT`; `/dev` could be renamed; `O_TRUNC` with `O_RDONLY` did nothing; a pipe read held the
  whole capacity (up to 1 MiB) while it waited; a pipe or FIFO open with no memory leaked an end or left a reader
  or writer counted for ever; a directory's permission checks were not one step with its change; names were
  composed a pair at a time (two files for one name); and EFS3 copied the program's memory under its mutex, so a
  fault that read a file of the same file system panicked (`mutex_lock`: already held).
- **Fix:** an offset lock per open file and an inode lock per vnode (Linux's `f_pos_lock` and `i_rwsem`); the
  directory's inode lock from the checks to the change, `chmod`/`chown` under the lock of what they change; devfs
  answers `..` of `shm`; a mount point or the root does not move (`EBUSY`); the truncate whatever the access mode; a
  pipe read allocates what is there after waiting; both pipe ends or neither, and a failed FIFO open undoes its
  counts; the whole of NFC (UAX #15) from tables `tools/gen_nfc.py` makes from Python's Unicode 16.0; EFS3 copies
  through a kernel buffer with no lock held.
- **Negative gates (QEMU):** 9, one per fix (6.10, 6.2 and 6.3 in one boot, each failing its own checks): shared
  offsets (records overwritten, records read twice), `O_APPEND` through separate opens with a yield (half the
  records lost), `/dev/shm` (3 checks), the rename of `/dev`, `O_TRUNC`, NFC (184 of 408 names wrong), the waiting
  reader (1028 KiB held), the pipe ends (an end and 4 allocations left), the FIFO (`EAGAIN` instead of the end of
  the file), the sticky bit with a yield (root's file removed in every round), and EFS3's copies (the panic). The
  fixed code passes with the same yields. 15 new `posixtest` checks (655), 4 new EFS3 self-test steps.
- **Not proven by a test:** the `O_APPEND` and sticky-bit races without a yield (their windows are a few
  instructions); the lock-order inversion with `mm->lock` alone; every code point of the NFC tables.
- **Full suite:** 20 of 21 in the joint run (`powercut` lost E7.10's getrandom timing check on a loaded host; it passed alone right after).
  `qemu/boot`, `vbox/boot` (402 s of its 600), `shell`, `persistence` and `python` pass on the final code.

## Pending sub-stages

Numbers are the review's; "M5.1" is the first bug of part 5 that only the Opus reviewers found ("Missed").
The severity is the highest Opus gave to the sub-stage's findings.

The list made on 2026-11-28 left out 16 real bugs, all rated low. On 2026-11-30 the project owner had them
put in the sub-stages below: 1.11, 3.F2, 3.F6, 5.2, 5.6, 6.5, 6.6, 7.4, 7.6, 7.7, 7.8, 7.9, 7.12, 9.11,
M7.1 and M9.3.

On 2026-12-03 the project owner placed three open points found in E7.9 and E7.10 (none in the review):
the unchecked block numbers and `ENOSPC` after a read error in E7.11, and EFS3's user copies under its mutex
in E7.14 (all three fixed); 3.F2 and 5.2 stay open until the end of E7.

| Sub-stage | What it fixes | Findings | Severity |
|---|---|---|---|
| **E7.13** Shell | A failed `exec` powers the machine off; `mv a b dir` overwrites `b`; built-in `env` ignores its arguments; `exec` with redirection; `$VAR` is not split into fields | 9.1, 9.5, M9.1, M9.2, 9.3, 9.4, 9.6, 9.7, 9.10, 9.12, 9.13, 9.11 | high |
| **E7.15** Processes and signals | `stop_wq` not woken; vfork's parent cannot be killed; timeout overflows; `access()`; futex clock; `renameat2`; `getrandom` without RDRAND; `setrlimit` ignored | 4.2, 4.4, 4.3, 4.5, 5.10, 4.10, M4.1, 4.7, 5.5, 5.7, 5.9, 5.11, 5.13, 5.14, 5.1, 5.6 | medium |
| **E7.17** Drivers and hardware (before E13) | AHCI timeout and error recovery; PCI; NMI; APIC; bootloader; the boot page tables have no NX; GPT entry sizes | 8.3, M8.1, M8.2, 8.7, 8.9, 8.10, 2.4, 2.6, 2.12, 1.2, 1.10, M1.1, 1.11, 6.6 | medium (real hardware) |
| **E7.18** Console and terminal (before E10) | OSC titles; wide characters; overlong UTF-8; `int3` gives SIGSEGV; terminal; RTC; font | 2.1, 2.2, 2.5, 9.8, 9.9, 9.14, 2.3, 2.11, and part 2's note on UTF-8 decoding | low |
| **E7.19** Build and tests | musl's completion marker and flag tracking; an FPU check that cannot fail; the cpython harness accepts a module that ran no test; harness; `uvm` self-test; `efs3.py` (indirect block rule, sparse files, directory checks); `put_number` of the old libc | 1.1, 1.4, 1.5, 1.6, 1.7, 1.9, 1.12, 10.1, 10.3, 10.4, 10.5, 10.7, 10.8, 10.10, 10.11, 10.12, M10.1, 3.F8, 7.4, 7.7, 7.8, M9.3 | medium |

## Open points

- **Shared anonymous memory** still grows its page array to the highest page touched (a 1 TiB
  `MAP_SHARED | MAP_ANONYMOUS` mapping touched at its end asks for 2 GiB with interrupts off): 3.F7's bound is the
  file's size, and such memory has no file. Not in the review; found in E7.16. A sparse index would fix it.
  **Settled for `memfd_create` in E8.3** ([`e8.3-framebuffer.md`](e8.3-framebuffer.md)): a memfd has a size, capped at
  1 GiB, and its page array never grows past it; plain `MAP_SHARED | MAP_ANONYMOUS` memory is still open.
- **E7.10's getrandom timing check** ("another thread runs during a long getrandom") fails on a loaded host:
  in the E7.12 runs, in one E7.16 QEMU run and in the joint run's `powercut`, each time with the host near 100% CPU;
  it passed on an idle host every time. A test robustness point, not a kernel bug; found in the joint run
  (2026-12-05). For the project owner to place (E7.19, build and tests, would fit).
- **3.F2 and 5.2** (low): a program that unmaps its own buffer during a call is killed with SIGSEGV, where
  Linux answers `EFAULT`. Doing it well is a redesign of every access to user memory (106 checks in six
  files, and the file systems, pipes, sockets and the terminal). Weighed in E7.8 and not started; the project
  owner kept it open **until the end of E7** (2026-12-03). E8 started on 2026-12-05 before the remaining
  sub-stages, and the owner set the new deadline: **before E11**, as a sub-stage of its own (2026-12-05,
  `project.md` decision log).
- **EFS3 after E7.11** (for E7.19, with `efs3.py`'s findings): `efs3.py` stops with a Python `struct.error` on
  an indirect block number past the image (read, not run); 7.4 is only partly gone (a write that fills the disk
  part-way still commits an indirect block for the block that failed); a corrupt bitmap that hands out a metadata
  block makes every later allocation fail with `EIO`, and there is no repair tool. Found in E7.11.
- **`vm.py` and a VirtualBox hiccup**: an empty answer of `list vms` is taken for a missing VM. Noticed in
  E7.8; for E7.19.
- **Time limits are tight** on a busy host (exception tests at 120 s, `test_tarfile` in a 2700 s session).
  Opened by E7.6; for E7.19. E7.9's first full run missed `test_tarfile` again; alone, back to back on one host,
  it took 1980 s on E7.9 and 2005 s on E7.8, at 33 to 36% host CPU, so host load alone is not a proven cause.
- **Suspicion, not verified:** when `rt_sigreturn` restores `rax = -EINTR`, the kernel may treat it as a
  system call to restart. Noticed in the E7.6 follow-up; for E7.15.
- **`clone` and an id that cannot be written**: the thread form of `CLONE_CHILD_SETTID`, and
  `CLONE_PARENT_SETTID`, return `EFAULT`; Linux ignores both. Noticed in E7.7; for E7.15.
- **`libpython3.14.so` differs** between the clean and the incremental build, for a reason not established
  (E7.6). The clean image was tested and passes.
- **`sendto` and `recvfrom` data lengths** are not cut to `INT_MAX` as Linux does (a length past the mapping is
  `EFAULT` either way, but a big mapped buffer is pre-faulted page by page). Not in the review; noticed in E7.12;
  for E7.15 or E7.19.
- **After E7.14** (not in the review): `getcwd` inside `/tmp/.shm` answers `/dev/shm` (a vnode does not know
  the path it was reached by); `sendfile` and `copy_file_range` with a `NULL` offset move the file offset without
  its lock (Linux does not lock there either); the kernel's mutex is not fair, so a thread that takes a lock again
  at once can keep another from it (seen only with a gate's yield inside the directory lock).
- **Known since E7.5** and not from the review: see "Recorded for later" in
  [`e7-cpython.md`](e7-cpython.md).
