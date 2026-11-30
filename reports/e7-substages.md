# OpalineOS — E7 sub-stages

As of 2026-11-30 · kernel 0.7.0-e7 · E7 closed on 2026-11-28; its sub-stages continue with the fixes of the code review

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
| E7.7 | `mm_write` and page protection | pending | | | |
| E7.8 | References to kernel objects | pending | | | |
| E7.9 | EFS3: size limits | pending | | | |
| E7.10 | Sleeping with interrupts off | pending | | | |
| E7.11 | EFS3 journal | pending | | | |
| E7.12 | Sockets | pending | | | |
| E7.13 | Shell | pending | | | |
| E7.14 | VFS | pending | | | |
| E7.15 | Processes and signals | pending | | | |
| E7.16 | Memory | pending | | | |
| E7.17 | Drivers and hardware | pending | | | |
| E7.18 | Console and terminal | pending | | | |
| E7.19 | Build and tests | pending | | | |

## Progress

- Building CPython (E7.1 to E7.5): **5 of 5** done.
- Fixing the review (E7.6 to E7.19, plus the fast boot): **2 of 15** done.
- Review bugs: the Opus verification left **120** (75 confirmed, 30 partly right, 15 the first review
  missed). **2** are fixed (5.8 and 5 Missed 2), **102** are in a pending sub-stage, and **16** are in
  none (listed at the end).

| | SE4 (before E7) | E7.5 | Fast boot | E7.6 | E7.6 follow-up |
|---|---|---|---|---|---|
| `posixtest` checks | 257 | 555 | 555 | 559 | **566** |
| Tests in the full suite | 15 | 18 | 18, then 20 | 20 | **20** |
| Last full suite | 15 of 15 | 18 of 18 | 18 of 18 | 17 of 20; the 3 that timed out passed when repeated | **20 of 20, single run** |
| CPython modules passing | — | 41 | 41 | 41, on the repeat | **41** |
| Start of the shell (QEMU) | — | about 51 s | about 4 s | about 4 s | about 4 s |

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

## Pending sub-stages

Numbers are the review's; "M5.1" is the first bug of part 5 that only the Opus reviewers found ("Missed").
The severity is the highest Opus gave to the sub-stage's findings.

| Sub-stage | What it fixes | Findings | Severity |
|---|---|---|---|
| **E7.7** `mm_write` and page protection | `CLONE_CHILD_SETTID` writes into a read-only mapping and changes a file opened `O_RDONLY`; `mm_map` accepts a writable shared mapping without write permission | 3.F12, 3.F10 | high |
| **E7.8** References to kernel objects | Descriptors, sockets and processes used without a reference while a call sleeps; a failed `clone` frees the process ignoring its references | M5.1, 5.4, 3.F15, 4.6, M4.2 | high |
| **E7.9** EFS3: size limits | `ftruncate` beyond 4 GiB reads out of bounds in the kernel; `pwrite` returns ENOSPC for EFBIG/EIO | 7.1, M7.2 | high |
| **E7.10** Sleeping with interrupts off | Page fault under a spinlock can hang the machine: TCSETS copy, `kernel_user_fault` with IF=0, `getrandom` | 2.9, 9.2, M5.3 | medium |
| **E7.11** EFS3 journal | I/O errors ignored in commit and replay; a failed operation still commits; truncate zeroes the block's tail before the commit | 6.1, 7.10, 7.2, 7.3, 7.11, 7.5 | medium |
| **E7.12** Sockets | `get_sockaddr` copies a 64-bit length to a stack buffer (latent overflow); `SCM_RIGHTS` cycles leak; descriptors in flight are not counted | 5.3, 8.1, 8.2 | medium (latent critical) |
| **E7.13** Shell | A failed `exec` powers the machine off; `mv a b dir` overwrites `b`; built-in `env` ignores its arguments; `exec` with redirection | 9.1, 9.5, M9.1, M9.2, 9.3, 9.4, 9.6, 9.7, 9.10, 9.12, 9.13 | high |
| **E7.14** VFS | `O_APPEND` and offsets not atomic; `..` in `/dev/shm`; renaming a mount point; `O_TRUNC` with `O_RDONLY`; pipe and FIFO leaks; permission race | 6.4, 6.2, 6.3, 6.10, 6.11, 6.12, M6.1, 6.13 | medium |
| **E7.15** Processes and signals | `stop_wq` not woken; vfork's parent cannot be killed; timeout overflows; `access()`; futex clock; `renameat2`; `getrandom` without RDRAND | 4.2, 4.4, 4.3, 4.5, 5.10, 4.10, M4.1, 4.7, 5.5, 5.7, 5.9, 5.11, 5.13, 5.14, 5.1 | medium |
| **E7.16** Memory | Bitmap scan from page 0; cache index not limited by the file size; sync does not track dirty pages; stack ranges never reused; heap sum can wrap | 3.F4, 3.F7, 3.F9, 3.F13, 3.F5 | medium |
| **E7.17** Drivers and hardware | AHCI timeout and error recovery; unbounded keyboard drain; PCI; NMI; CR4 SSE bits; ACPI; APIC; bootloader | 8.3, M8.1, M8.2, 8.6, 8.7, 8.9, 8.10, 2.4, 2.6, 2.10, 2.7, 2.8, 2.12, 1.2, 1.10, M1.1 | medium (real hardware) |
| **E7.18** Console and terminal | OSC titles; wide characters; overlong UTF-8; `int3` gives SIGSEGV; terminal; RTC; font | 2.1, 2.2, 2.5, 9.8, 9.9, 9.14, 2.3, 2.11, and part 2's note on UTF-8 decoding | low |
| **E7.19** Build and tests | musl's completion marker and flag tracking; an FPU check that cannot fail; the cpython harness accepts a module that ran no test; harness; `uvm` self-test | 1.1, 1.4, 1.5, 1.6, 1.7, 1.9, 1.12, 10.1, 10.3, 10.4, 10.5, 10.7, 10.8, 10.10, 10.11, 10.12, M10.1, 3.F8 | medium |

## Open points

- **Time limits are tight** on a busy host (exception tests at 120 s, `test_tarfile` in a 2700 s session).
  Opened by E7.6; for E7.19.
- **Suspicion, not verified:** when `rt_sigreturn` restores `rax = -EINTR`, the kernel may treat it as a
  system call to restart. Noticed in the E7.6 follow-up; for E7.15.
- **`libpython3.14.so` differs** between the clean and the incremental build, for a reason not established
  (E7.6). The clean image was tested and passes.
- **Known since E7.5** and not from the review: see "Recorded for later" in
  [`e7-cpython.md`](e7-cpython.md).

### Review bugs in no sub-stage

Found while writing this file (2026-11-30): the list of sub-stages made on 2026-11-28 leaves out 16 real
bugs, all rated low by Opus. They wait for the project owner's decision.

| Finding | What | Where it would fit |
|---|---|---|
| 1.11 | The boot page tables have no NX until `vmm_init` | E7.17 |
| 3.F2, 5.2 | User memory used after the mm lock is released (ends in SIGSEGV, not in corruption) | E7.8 or E7.15 |
| 3.F6 | Double-free detection is cleared when the block is reused | E7.16 |
| 5.6 | `setrlimit` accepted and ignored (already a known bug) | E7.15 |
| 6.5 | Name composition handles only a pair of adjacent code points | E7.14 |
| 6.6 | GPT entry sizes that are not a multiple of 128 | E7.17 |
| 7.4, 7.7, 7.8 | `efs3.py`: fsck rule for the indirect block, sparse files, directory checks | E7.19 or E7.11 |
| 7.6 | Blocks freed in a transaction can be reused in it (no current operation does) | E7.11 |
| 7.9, 7.12, M7.1 | EFS3 with a crafted image: `readdir`, super block and journal bounds | E7.9 or E7.11 |
| 9.11 | `$VAR` is not split into fields in the shell | E7.13 |
| M9.3 | `put_number` of the old libc: sign after the padding | E7.19 |
