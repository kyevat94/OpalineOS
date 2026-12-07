# OpalineOS history

A record of everything done in OpalineOS, stage by stage, with dates and commits. The plan and the
design decisions live in [`project.md`](project.md); this file tells **what happened and when**. It is
updated in every conversation: every change goes in here, newest first in the timeline. Stage reports
are in [`reports/`](reports/).

- Dates are YYYY-MM-DD (Brasília time).
- "Push" is when the work was sent to GitHub
  ([kyevat94/OpalineOS](https://github.com/kyevat94/OpalineOS), branch `main`).
- The E0 and E1 commits show 2026-11-19 in git because they were rewritten (the author e-mail was
  replaced by the private GitHub address); the real dates are below.

---

## Timeline

| Date | Stage | Delivery | Commit | Push |
|---|---|---|---|---|
| 2026-12-06 | Help and version | The shell's `help` rewritten at the project owner's request: one command per line, colors and aligned columns, topics with blank lines between them, every built-in (also `exec`, `sh -c`, the `;`, `&&`, `||` operators and the quotes) and the installed programs, a screenful at a time on the terminal (Enter, q; pages break between topics), `help TOPIC`, plain text when redirected; the version now changes with every sub-stage (`0.8.0-e8.3`, rule in `project.md` 5.2) and lives in `kernel/include/opaline/version.h`, and `uname` uses it (it still said `0.6.2-se2`); the VirtualBox VM's disk rebuilt | `f97c284`, docs: the commit after it | — |
| 2026-12-06 | E8.3 | The screen and shared memory for user space, the third sub-stage of E8: `/dev/fb0` (Linux's fbdev ioctls, a write-combining `MAP_SHARED` mapping of the screen as device memory with no reference counts, root's, mode 0600); `KDSETMODE` `KD_GRAPHICS`/`KD_TEXT` on the terminal, the console drawing into a copy of the screen meanwhile and putting it back (also when the owner process ends or is killed, and on a panic); `memfd_create` (Linux 319), anonymous shared memory whose size, 1 GiB at most, bounds its page array (settles E7.16's open point for this use); new `fbtest`, 30 `posixtest` checks, `qemu/framebuffer` and `vbox/framebuffer` (every pixel of the screen), four negative gates | `42ee7a0`, docs | not pushed |
| 2026-12-06 | E8.2 | Keyboard layouts, the second sub-stage of E8: US, US-International and ABNT2 as data files in `assets/keymaps` (levels, AltGr, dead keys, shared combinations), turned into the text terminal's table at build time by `tools/gen_keymaps.py`; chosen by `keymap=NAME` on the command line (default US) or by `loadkeys NAME` (new terminal ioctls; `sys_ioctl` now takes the request as an unsigned int, as Linux does); the line editor inserts a multibyte character whole; "ação, über, ñ" arrives as the right UTF-8 in ABNT2 and US-International; new boot self-test `TEST_OK E8 layouts`, `qemu/layouts` and `vbox/layouts`, negative gates for the three fixes | `694fd17`, `fe19f69` | pushed on 2026-12-06 (branch `claude/e8-2-layouts-3f17c3`, not merged) |
| 2026-12-06 | VM fix | The VirtualBox VM would not start after E8.1: the suite had run from a worktree, every VirtualBox test left the shared VM on the disk and serial log of the checkout that ran it, and that worktree was removed; the VM was repaired, and the VirtualBox tests now put back the disk and log the VM had before them (not one that no longer exists); `tools/vm.py` only; the VirtualBox tests pass from a worktree and from the main checkout, with a negative gate | `87791e0`, docs `98147c3` | 2026-12-06 |
| 2026-12-05 | E8.1 | Input in the kernel, the first sub-stage of E8: the MADT and the I/O APIC (ISA interrupts with their overrides; the PIC stays masked), the PS/2 keyboard and an IntelliMouse by interrupt (IRQ 1 and 12 drain the i8042 into rings, a kernel thread decodes, a 10 ms poll as fallback), `/dev/input/event0` and `event1` in Linux's evdev format (mode 0600 root, the ioctls libevdev asks for, `EVIOCGRAB`), and four E7.17 findings in these files: 8.6 (unbounded keyboard drain), 2.7 and 2.8 (ACPI table lengths), 2.10 (CR4 SSE bits); the text terminal: Caps Lock toggles only on a press, the two Shifts count apart, and no key reaches it while a program holds the keyboard grab, as on Linux; new tests `qemu/input`, `vbox/input`, `qemu/no-i8042` and an interrupt self-test; two fresh reviews, two fix rounds; full suite 24 of 24 in a single run | `6bf7686` to `701bc89`, docs `3fe43c0` | 2026-12-06 |
| 2026-12-05 | 3.F2/5.2 | The project owner set the new deadline of findings 3.F2 and 5.2: before E11, as a sub-stage of its own (user-memory copies that can fail, as Linux's exception table); `project.md` 3.2 has no open question left; documents only | `c0977a0` | 2026-12-05 |
| 2026-12-05 | E8 order | The project owner decided that E8 starts now, before E7.13, E7.15, E7.17, E7.18 and E7.19; findings 8.6, 2.7, 2.8 and 2.10 move from E7.17 into E8.1, the rest of E7.17 goes before E13 and E7.18 before E10; the recommended new deadline of 3.F2/5.2 becomes "before E11" (still for the owner to confirm); documents only | `772544f` | 2026-12-05 |
| 2026-12-05 | E8 plan | Before any E8 code, what the stage requires and the owner's decisions: apps talk to the compositor over a unix socket with our own binary protocol and `memfd` buffers; our own font rasterizer (no FreeType); static Inter 400/600 with Noto Sans Symbols 2 and Noto Sans Math; evdev input; seven sub-stages; nine gaps between the documents and the code, each placed; two questions left in `project.md` 3.2 (order with E7.17/E7.18, new deadline of 3.F2/5.2); documents only | `7f1ab4a` | 2026-12-05 |
| 2026-12-05 | Joint suite | E7.12, E7.16 and E7.14 merged on `main` (E7.16 fast-forward, E7.14 merge `22d24a9`; only `history.md`, `project.md` and `reports/e7-substages.md` conflicted, both sides kept) and run once through the full suite, as the project owner decided: 20 of 21; `powercut` lost E7.10's getrandom timing check on a host at 93% CPU and passed alone right after on an idle host; `cpython` 41 modules, `test_tarfile` 659 s; the timing check's sensitivity to load is a new open point | `22d24a9`, `04d5c8c`, docs `76f440f`, `14cf3f2` | 2026-12-05 |
| 2026-12-05 | E7.14 | The VFS: a file's offset and `O_APPEND` were not atomic (review 6.4: two threads writing through one open file, or two processes appending through their own opens, overwrote each other); `..` and `getcwd` failed in `/dev/shm` (6.2); a mount point could be renamed (6.3); `O_TRUNC` with `O_RDONLY` did nothing (6.10); a pipe read allocated the whole capacity before it waited (6.11), and pipe and FIFO opens that ran out of memory leaked an end or a count (6.12, M6.1); a directory's permission checks were not one step with its change (6.13); names were composed a pair at a time (6.5); and EFS3 copied the program's memory under its mutex (the open point of E7.10: a panic if the fault read a file of the same file system); now an offset lock per open file and an inode lock per vnode (Linux's `f_pos_lock` and `i_rwsem`, also held by directory changes from their checks on), the whole of NFC from tables made from Python's Unicode 16.0, and EFS3 copies through a kernel buffer with no lock held; `posixtest` 655 checks, 4 new EFS3 self-test steps; 20 of 21 in the joint run (`powercut` lost E7.10's getrandom timing check on a loaded host; it passed alone right after) | `188eb72`, `46b9404`, `8afbecf`, `31d7270`, `a4214da`, docs `c402e50`; merged `22d24a9` | 2026-12-05 |
| 2026-12-05 | E7.16 | Memory: runs of pages were searched from page 0 with interrupts off (review 3.F4); a file's page cache grew its index to any offset a mapping asked for (3.F7); a sync wrote back every cached page while holding `mm->lock` (3.F9); kernel stack ranges were never reused (3.F13); a size near 2^64 wrapped to a one-page block (3.F5); a freed object came back at the next allocation, so a stale double free went unseen (3.F6); now next fit over whole bitmap words, the index stops at the file's size, only pages a shared mapping wrote are written back (`msync` without `mm->lock`), freed stack ranges are reused, wrapping sizes get `NULL`, and freed small objects wait in a quarantine of 64; six new boot self-tests; `posixtest` 640 (unchanged); 20 of 21 in the joint run (`powercut` lost E7.10's getrandom timing check on a loaded host; it passed alone right after) | `bdc2fff` | 2026-12-05 |
| 2026-12-04 | E7.12 | Sockets: an address length was checked as 32 bits but copied as 64 into a stack buffer (latent overflow, review 5.3); sockets passed over themselves with `SCM_RIGHTS` were never freed (8.1); descriptors in flight were neither counted nor limited (8.2); now the length is an `int` throughout, a collector (Linux's algorithm) frees unreachable sockets in flight at the next release of a socket, and a non-root user with more than `RLIMIT_NOFILE` descriptors in flight gets `ETOOMANYREFS`; `posixtest` 640 checks; 20 of 21 in the joint run (`powercut` lost E7.10's getrandom timing check on a loaded host; it passed alone right after); two earlier runs here failed only on host-load time limits | `a1dafba` | 2026-12-05 |
| 2026-12-03 | Test fix | `posixtest` typed in the shell had 18 failures, all from the test: it ran itself again through `argv[0]` (only `posixtest` under the shell) and took the terminal back without leading its session; fixed in the test (path from `AT_EXECFN`; terminal checks only in a session leader), and the suite's `shell` test now types `posixtest`; no kernel change; full suite green (21 tests, a single run) | `3765ccf` | 2026-12-04 |
| 2026-12-03 | E7.11 | The EFS3 journal and errors: a commit or a replay that met a disk error still marked its transaction done (review 6.1, 7.10), a failed operation still committed what it had staged (7.2, 7.3, 7.11), a cut zeroed its last block on the disk before its transaction (7.5), and a block freed in a transaction could be freed at once when memory ran short (7.6); block numbers from the disk were used unchecked (a crafted image could overwrite the inode bitmap or panic the kernel), and creating a file answered `ENOSPC` after a read error; now a failed operation changes nothing, a commit error keeps the transaction for the next mount and makes the file system refuse changes until then, a replay error fails the mount, and bad block numbers give `EIO`; `posixtest` 631 (unchanged), new EFS3 self-tests; full suite 21 of 21 in a single run | `3b00153` | 2026-12-03 |
| 2026-12-03 | Docs | Three open points of E7.9 and E7.10 placed: two in E7.11, one in E7.14; 3.F2 and 5.2 stay open until the end of E7 | `1db0431` | 2026-12-03 |
| 2026-12-02 | E7.10 | Sleeping with interrupts off: `TCSETS` and `getrandom` copied user memory under a spinlock, so another thread's `munmap` could make the kernel serve a fault with interrupts off and hang the machine, set the terminal to zeros, or stop it for seconds (review 2.9, 9.2, M5.3); both copy outside the lock, and a fault on user memory with interrupts off now panics with its cause (an oops on Linux); `posixtest` 631 checks and a new `irq-fault` boot test; full suite 21 of 21 in a single run | `bad35dd` | 2026-12-02 |
| 2026-12-01 | E7.9 | EFS3 size limits: `ftruncate` past the biggest file (about 4 GiB) let any program make the kernel read out of bounds, up to a panic (review 7.1); every size now stops there with `EFBIG`, as on Linux, and bigger files left on a disk are cut to it; crafted images: `readdir` records, the superblock's areas and journal transactions are checked (7.9, 7.12, M7.1); `EIO` instead of `ENOSPC` (M7.2); `posixtest` 628 checks and an EFS3 kernel self-test; full suite 20 of 20 on its second run (the first lost `test_tarfile` to its time limit; alone, it is no slower than on E7.8) | `39194f5` | 2026-12-02 |
| 2026-11-30 | E7.8 | System calls hold references to the files, sockets, directories and processes they use: another thread's `close()` could panic the kernel (review M5.1, 3.F15, 5.4, 4.6, M4.2); `poll` and `select` keep their files while they wait, as on Linux; 3.F2 and 5.2 left as an open point; `posixtest` 613 checks; full suite green (20 tests, a single run) | `0f1bea4` | 2026-11-30 |
| 2026-11-30 | E7.7 | `clone(CLONE_CHILD_SETTID)` no longer writes where the program cannot (an unprivileged program could change a file it opened read-only, review 3.F12), and `mm_map` refuses a writable shared mapping without write permission (3.F10); `posixtest` 586 checks; full suite green (20 tests, a single run) | `38b79ec` | 2026-11-30 |
| 2026-11-30 | Docs | The 16 review bugs that were in no sub-stage put in E7.8 to E7.19 | `46decab` | 2026-11-30 |
| 2026-11-30 | Docs | `reports/e7-substages.md`: one report of every E7 sub-stage, done and pending; every sub-stage updates it from now on | `94a30da` | 2026-11-30 |
| 2026-11-30 | E7.6 follow-up | A signal handler outside user space kills the process instead of panicking the kernel; `posixtest` 566 checks; full suite green (20 tests, a single run) | `85a8a16` | 2026-11-30 |
| 2026-11-30 | E7.6 | `rt_sigreturn` copies the signal frame once (a kernel panic and a kernel-memory leak from any program, review 5.8); `posixtest` 559 checks; 20 tests pass, but not in a single run (3 failed on an overloaded host and passed when repeated) | `9f975ba` | 2026-11-30 |
| 2026-11-30 | E7 fast boot | Correction: `fast-boot` tests (QEMU and VirtualBox) for the kernel side, and the report's "fresh build" claim fixed (the build was incremental) | `8d535f2` | 2026-11-30 |
| 2026-11-29 | E7 fast boot | A normal boot skips the self-tests and reaches the shell in about 4 s in QEMU (was about 51 s); `selftest` on the command line runs them, and `vm.py` passes it in every test that needs them; full suite green (18 tests) | `3afa0c0` | 2026-11-29 |
| 2026-11-28 | E7 | The boot ends with "OpalineOS 0.7.0-e7 ready." (from `OPALINE_VERSION`) instead of the fixed "Stage E6 complete." | `ac88cf7` | 2026-11-29 |
| 2026-11-28 | Review | Opus verification of the full code review: eight Opus 5.5 reviewers re-checked all 134 Haiku findings (75 confirmed, 30 partly, 23 not bugs, 3 fixed since, 3 unverifiable) and found 15 more; verified priorities in `reports/code-review-2026-11-28.md` (no code changed) | `5849c7f` | 2026-11-28 |
| 2026-11-28 | E7 ✅ | Closing: full suite green (18 tests, VirtualBox included), docs, README with the REPL, kernel 0.7.0-e7, `test_tarfile` budget 600 s | `c2652f8` | 2026-11-28 |
| 2026-11-28 | E7.5 | Private file mappings share the page cache: Python starts in 0.22 s instead of 1.26 s | `39076a4`, `8e389ce`, `ff6aa7d` → `0321131` | 2026-11-28 |
| 2026-11-28 | E7.5 | `multiprocessing` tests that need AF_INET ignored | `ceab272` | 2026-11-28 |
| 2026-11-28 | E7.5 | `test_subprocess`: AF_INET and `sleep`-command tests ignored, 450 s budget | `160fc75` | 2026-11-28 |
| 2026-11-28 | E7.5 | `test_tarfile` budget raised to 450 s | `460e81c` | 2026-11-28 |
| 2026-11-28 | E7.5 | `PATH_MAX` 1024 → 4096 as on Linux (found by `test_tarfile`) | `f7297b7` → `4f11871` | 2026-11-28 |
| 2026-11-28 | Review | Full code review E0–E7.5 by ten Haiku 5.5 analysts, consolidated in `reports/code-review-2026-11-28.md` (no code changed) | `411f895` | 2026-11-28 |
| 2026-11-28 | Docs | Reports moved to `reports/` and translated to English; this file in English | `f52b141`, `0fe62de` | 2026-11-28 |
| 2026-11-28 | Docs | This history file | `dcb27ba` | 2026-11-28 |
| 2026-11-28 | E7.5 | `cpython` test in 3 parallel QEMU sessions (not yet run in full) | `06ac9df` | 2026-11-28 |
| 2026-11-28 | E7.5 | CPython test list, `pipe2(O_NONBLOCK)`, `lseek` on `/dev/null`, 256 descriptors | `024de28` | 2026-11-28 |
| 2026-11-28 | E7.5 | `#!` scripts, `/bin/sh` and `/usr/bin/env`, the shell runs scripts and accepts `;` `&&` `\|\|` | `75d0952` | 2026-11-28 |
| 2026-11-27 | E7.5 | Long `getcwd`, `getrusage`, priorities, pipe size, CPU clocks | `ff5dcb0` | 2026-11-28 |
| 2026-11-27 | E7.5 | CPython test-suite findings: `renameat`, `sched_getaffinity`, `rt_sigtimedwait` | `7d5be16` | 2026-11-28 |
| 2026-11-27 | E7.5 | `/dev/shm`, `multiprocessing` | `c32a0e3` | 2026-11-28 |
| 2026-11-27 | E7.5 | `sendmsg`/`recvmsg`, `SCM_RIGHTS`, `SCM_CREDENTIALS`, socket options | `ec01176` | 2026-11-28 |
| 2026-11-27 | E7.5 | AF_UNIX sockets: message queues, datagrams, seqpacket | `17a2d66` | 2026-11-28 |
| 2026-11-27 | E7.5 | AF_UNIX stream sockets | `935b6b0` | 2026-11-28 |
| 2026-11-27 | E7.5 | Named pipes, socket inodes, `mknod`, `fallocate` | `229b2a7` | 2026-11-28 |
| 2026-11-27 | E7.5 | `execveat`, `times`, `waitid`, `sched_*`, `fadvise64`, `fchmodat2` | `c0aeccc` | 2026-11-28 |
| 2026-11-27 | E7.5 | `truncate`, CPython tests on the disk, incremental kernel build | `5631582`, `c4eaef2`, `35d4061` | 2026-11-28 |
| 2026-11-27 | E7.4 | Dynamic Python, `ctypes`, headers, third-party C extension, `statfs` | `9da868d`, `6af93f0`, `3af8708` | 2026-11-28 |
| 2026-11-27 | E7.3 | zlib 1.4, SQLite 3.54.1, libffi 3.8.2, new system calls | `ad3f948`, `34b7018`, `7f245fb` | 2026-11-28 |
| 2026-11-27 | E7.2 | Python REPL on the console | `77f54fa` | 2026-11-28 |
| 2026-11-27 | E7.1 | Static CPython 3.14.7, stdlib on the disk | `3a092a0`, `a948455` | 2026-11-28 |
| 2026-11-27 | SE4 ✅ | Independent review with subagents, about 40 fixes | `4cbb140` | 2026-11-27 |
| 2026-11-26 | Design | Dark theme in the mockup | `385943c` | 2026-11-27 |
| 2026-11-21 | SE3 ✅ | termios, `select`, `O_NONBLOCK`, new shell on musl | `1365e04` | 2026-11-21 |
| 2026-11-21 | SE2 ✅ | EFS3 journal, symbolic and hard links | `3a62015` | 2026-11-21 |
| 2026-11-21 | Design | Soft relief (neumorphism), `opaline-relief`, desktop mockup | `40b3d67`, `5d9b829` | 2026-11-21 |
| 2026-11-21 | SE1 ✅ | Copy-on-write, shared memory, real clock, permissions, job control | `ddb012d` | 2026-11-21 |
| 2026-11-20 | E6 ✅ | POSIX layer, musl, dynamic linker | `8510111` | 2026-11-20 |
| 2026-11-19 | E5 ✅ | AHCI, EFS3, VFS, pipes, terminal, shell; line editing and ACPI power off | `3aa7629`, `9fc7691`, `0bf5b2f` | 2026-11-19 |
| 2026-11-19 | E4 ✅ | User-mode processes, ELF, system calls | `319633b` | 2026-11-19 |
| 2026-11-19 | E3 ✅ | APIC timer, threads, preemptive scheduler | `880c1fc` | 2026-11-19 |
| 2026-11-19 | E2 ✅ | Physical memory, paging, heap | `a2b2b7f` | 2026-11-19 |
| 2026-11-17 | E1 ✅ | 64-bit kernel, UTF-8 console, exceptions | `d363197` | 2026-11-19 |
| 2026-11-17 | E0 ✅ | Toolchain, UEFI bootloader, disk image | `4066036` | 2026-11-19 |
| 2026-11-17 | Concept | Name, architecture, license, stage plan | — | — |

---

## Concept — 2026-11-17

- The project started as **ErickOS 3**, successor of ErickOS v2 (a 32-bit BIOS system without
  paging). The decision was to write a **new kernel** instead of evolving v2: x86-64, UEFI, user mode
  (ring 3), ELF64 executables.
- The initial plan for an own language (PyOS 3, compiled ahead of time) was replaced by the
  **official CPython** on **musl** and a **POSIX** layer, to use the real ecosystem (pip, PyPI). Extra
  speed with mypyc/Cython.
- **Modular monolithic** kernel; **mixed** system-call ABI: Linux x86-64 numbering for POSIX, plus own
  calls from 1000.
- Name chosen: **OpalineOS** (name research in appendix A of `project.md`). The UI toolkit was first
  called `opaline-vitrum`, with a dark glass and coral look.
- License **GPL-3.0-or-later** for the system and **LGPL-3.0-or-later** for libraries used by apps; an
  SPDX header in every source file, copyright "The OpalineOS authors".
- Everything in **English** (UI, APIs, code, technical documentation), with the UI in en-US and pt-BR
  switchable without restarting; `project.md` stays in Portuguese.
- Long-term goal: run on a real PC, with **dual boot** alongside Windows. Inter font.
- Stage roadmap E0 to E15 written in `project.md` (section 8).

## E0 — toolchain and disk image (done 2026-11-17)

- Build with clang/lld/NASM driven by `tools/build.py`; a minimal UEFI bootloader; a GPT/FAT32 image
  written by our own Python script (`tools/mkimage.py`).
- Headless automated tests on QEMU (with OVMF) and VirtualBox (`tools/vm.py`), reading the serial
  port. QEMU 11.1 installed. Git repository created.

## E1 — 64-bit kernel (done 2026-11-17)

- Higher-half kernel, UTF-8 console on the framebuffer with our own font (derived from DejaVu Sans
  Mono), GDT/TSS/IDT, a panic screen with exception diagnostics.
- VirtualBox lesson: its firmware crashes in `ExitBootServices` with OS-reserved memory types; the
  bootloader uses only `EfiLoaderData`.

## E2 — memory (done 2026-11-19)

- Physical page bitmap, own page tables (W^X, NX, no identity mapping, write-combining framebuffer), a
  slab heap with double-free detection, a self-test at every boot.

## E3 — scheduler (done 2026-11-19)

- LAPIC timer at 1000 Hz calibrated against the PIT, kernel threads with a preemptive round-robin
  scheduler (10 ms slices), guard-paged stacks, spinlocks.

## E4 — user mode (done 2026-11-19)

- Processes with their own address space, an ELF64 loader, SYSCALL/SYSRET with Linux numbering and
  pointer checks, per-thread FPU state; a crashing program ends only its own process.

## E5 — files and terminal (done 2026-11-19)

- PCI + AHCI, a block cache, an **EFS3** root partition (our own file system, UTF-8 names in NFC), VFS,
  devfs, pipes, a terminal with a PS/2 keyboard, `spawn` + `wait4`, a minimal shell.
- `tools/efs3.py` builds EFS3 images on Windows and runs fsck. New tests: a shell typed by QEMU and
  persistence across two boots with fsck.
- Afterwards: terminal line editing (arrows, Home/End, history), a blinking cursor, ACPI power off and
  reboot; leaving the main shell powers the machine off.
- The repository was published on GitHub (public) on 2026-11-19, with the private GitHub e-mail.

## E6 — POSIX and musl (done 2026-11-20)

- Unmodified musl 1.2.6, built by our own script (`tools/ports/musl.py`, SHA-256 verified, a CVE
  patch), `libc.so` as the dynamic linker `/lib/ld-musl-x86_64.so.1`.
- Kernel: per-process memory with demand paging, `mmap`/`munmap`/`mprotect`/`brk`, signals,
  `fork`/`execve`, threads and futex. `posixtest` (a C program on musl) runs at every boot, dynamic and
  static.

## SE1 — what E6 simplified (done 2026-11-21)

- Sub-stages SE1–SE4 were created at the project owner's request, to settle everything left simplified
  before E7.
- Page reference counts, copy-on-write, real `MAP_SHARED` with a page cache coherent with
  `read`/`write`, shared futexes, `mremap`, `execve` with several threads, a real clock (RTC), file
  times, users and POSIX permissions (the system still boots as root; login comes in E15), setuid
  programs, process groups and job control (Ctrl+C, Ctrl+Z, `fg`), `poll`/`ppoll`.

## Design — soft relief (2026-11-21)

- The look changed from **glass** to **soft relief (neumorphism)**: opaque surfaces, cached light and
  shadow, porcelain beige with a deep teal accent. Reason: without a GPU, glass blur is expensive.
- Toolkit renamed to **`opaline-relief`** (`from opaline import relief as rl`); the system's name stays
  OpalineOS.
- Desktop layout: no docks or side/bottom bars; a thin bar at the top is the taskbar. An interactive
  HTML mockup (`docs/mockup/opaline-desktop.html`) was approved by the project owner; sunken
  accent-colored elements use a dark inner shadow.

## SE2 — journal and links (done 2026-11-21)

- EFS3 version 2 with an ordered-mode metadata **journal** (one transaction per operation, a commit
  with a checksum, replayed at mount, orphans freed), **symbolic** and **hard** links.
- Power-cut test: the disk "loses power" at 10 points of a workload of about 1,200 writes, and fsck is
  clean every time.

## SE3 — terminal and shell (done 2026-11-21)

- termios (canonical and raw mode, `VMIN`/`VTIME`), `select`/`pselect6`, real `O_NONBLOCK`.
- **New shell** in C on musl (`programs/sh`), with `fork`/`execve`, environment variables,
  `$VAR`/`$?`, `export`/`unset`/`env`, `ln`; the terminal is restored after every program.

## Design — dark theme (2026-11-26)

- A dark version of the mockup from the project owner's reference (graphite with the same relief, a
  brighter teal accent) and a **Dark Mode / Light Mode** button in the quick settings.
- Fixed the System Monitor's Processes panel, which did not show.

## SE4 — independent review (done 2026-11-27)

Full report: [`reports/se4-review.md`](reports/se4-review.md).

- **Review** with Claude Code Review and four reviewer subagents, one per area (memory and processes;
  system calls and signals; file systems; terminal, shell and tests), over about 8,000 lines changed
  since E5. About 30 findings; 6 of them security (a read-only file could be rewritten; a binary swap
  during setuid `execve`; four ways for an ordinary program to crash the kernel). The EFS3 journal had
  no findings.
- **Fixes** made by builders in parallel, each in its own copy of the repository (git worktree) and its
  own QEMU port; every fix comes with a test that fails without it.
- **Second review**, of the fixes only: 8 more findings, also fixed.
- **Project owner's decisions**: trailing slash in names as on Linux; a lone Esc ignored in canonical
  mode; `TIOCSCTTY` with EPERM and the terminal's session cleared when its leader exits.
- **Second wave**: performance (`read()` with a shared mapping, untouched pages), terminal echo, futex,
  deleting huge files in several transactions, interval timers (`setitimer`, `alarm`).
- `posixtest` went from 149 to 257 checks; full suite (15 tests, QEMU and VirtualBox) green.
  Kernel 0.6.4-se4.

## E7 — CPython (2026-11-27 to 2026-11-28, done)

Report: [`reports/e7-cpython.md`](reports/e7-cpython.md). Project owner's decisions: **CPython 3.14.7**
(same as the Windows Python used by the build), **our own build script** (`tools/ports/cpython.py`, no
autoconf/make/WSL) and the standard library as `.py` + `.pyc` files in `/system/lib/python3.14`.

- **E7.1** (2026-11-27): static CPython with 71 modules, stdlib on the disk (which grew from 128 to
  512 MiB), `sysconfig`, `decimal`, `xml`; the kernel gained `socketpair`, `sendto`/`recvfrom` and
  `FIONBIO` for asyncio. A `python` test with a smoke script.
- **E7.2** (2026-11-27): the `_pyrepl` REPL on the console, with colors and syntax highlighting; the
  console learned the Linux terminal's ANSI codes; `TERM=linux`.
- **E7.3** (2026-11-27): zlib 1.4 (GPG signature verified), SQLite 3.54.1, libffi 3.8.2 and `_ctypes`;
  system calls `prctl`, `getsockname`, `sendfile`, `copy_file_range`, `preadv2`/`pwritev2`,
  `membarrier`.
- **E7.4** (2026-11-27): dynamic Python (`libpython3.14.so` + 50 `.so` modules), `python3-static` as a
  fallback, the full `ctypes` package, headers in `/system/include/python3.14`, a third-party C
  extension as a `.so`, `statfs`.
- **E7.5** (from 2026-11-27): a subset of CPython's official test suite.
  - Incremental kernel build; CPython's tests installed on the disk.
  - The kernel gained what the suite showed was missing: `truncate`, `execveat`, `times`, `waitid`,
    scheduler calls, named pipes, socket inodes, `mknod`, `fallocate`, **complete AF_UNIX sockets**
    (stream, datagram, seqpacket, descriptor and credential passing, options), `/dev/shm` (for
    `multiprocessing`), `rt_sigtimedwait`, `getrusage`, priorities, precise CPU clocks, `#!` scripts,
    `/bin/sh` and `/usr/bin/env`, 256 descriptors per process.
  - Project owner's decision (2026-11-28): **file names must be valid UTF-8** (the kernel rejects
    invalid ones with EINVAL, unlike Linux); CPython tests that depend on it are ignored with that
    reason.
  - Module list and exceptions in `tests/python/cpython_tests.txt`.
  - **The `cpython` test** runs 41 modules in three parallel QEMU sessions. The first full run found
    two problems, neither a kernel hang: `test_tarfile`'s "endless" `rmtree` was a slow fallback
    walk after the old 64-descriptor limit (already raised to 256), and the module also found
    `PATH_MAX` at 1024 (Linux's is 4096; fixed); and the `test_subprocess` "hang" was its own timeout on tests that need
    AF_INET or a `sleep` command (ignored with those reasons, budget raised). Five `multiprocessing`
    tests that need AF_INET were ignored too. In the end: 41 modules, 40 ignore patterns, each under
    its reason, all `SUCCESS`.
  - **Speed** (2026-11-28): private file mappings now share the file's page cache instead of copying
    every page of `libc`, `libpython` and the modules on each `execve`. A cache page is mapped
    read-only and copied on the first write; a page not yet written follows the file, as on Linux;
    truncation and `write()` update the cache under its lock. `python3 -c pass` went from 1.26 s to
    0.22 s, and most CPython test modules became 2 to 6 times faster (`test_subprocess`: 1256 s →
    288 s). Two fresh reviews; their findings (truncate and write atomicity, sync at the last shared
    unmap, races with the cache's creation) were fixed before the merge. `posixtest` at 555 checks.
  - `test_tarfile` looked slower after the change (2088 s in the full run, 1909 s alone), but a builder
    could not reproduce it (410 s and 444 s alone), and running both kernels side by side showed the
    new one slightly faster (345 s against 385 s of test time). Its time depends on how busy the host
    is (from 410 s to 1995 s on the same commit), so its budget went from 450 s to 600 s.
- **Closing** (2026-11-28): full suite green, 18 tests (boot and the 9 exception tests, terminal echo,
  shell, persistence, power cut, `python`, `repl`, `cpython`; boot on VirtualBox with the 512 MiB
  disk). `project.md` (E7 ✅, section 10.1.12, decisions), README with a REPL screenshot, kernel
  0.7.0-e7.

## Full code review — 2026-11-28

- Ten Haiku 5.5 subagents, acting as senior code analysts, each read one part of the code written from
  E0 to E7.5 (boot and build; architecture and console; memory; processes; system calls and signals;
  VFS and pipes; EFS3; AF_UNIX and drivers; terminal and shell; tests and tooling), read-only and
  without talking to each other. The orchestrator (Opus 5.5) consolidated their reports into
  [`reports/code-review-2026-11-28.md`](reports/code-review-2026-11-28.md) and spot-checked three
  findings in the code (all confirmed). No code was changed: the report is the input for a later,
  deeper Opus 5.5 review of each part.
- About 140 findings, none rated critical. Top themes: user memory used after a blocking wait or with
  the mm lock released, a lost futex wakeup, the page cache surviving truncation, EFS3 operations that
  commit after a failure, `SCM_RIGHTS` descriptors never collected or accounted, a non-cryptographic
  `getrandom`, an AHCI timeout that does not abort the command, and a failed `exec` in the shell that
  powers the machine off.

## Opus verification of the code review — 2026-11-28

- Before E8, the project owner asked for the Haiku review to be checked by Opus 5.5 at high effort,
  analysis only. Eight Opus reviewers (read-only, fresh context, one or two parts each) re-read every
  finding against the code at `0db6f9f`; the orchestrator re-checked the three most surprising verdicts.
  Their tables went into [`reports/code-review-2026-11-28.md`](reports/code-review-2026-11-28.md), next
  to each Haiku table, with totals and a new priority list.
- Result: 134 findings — 75 confirmed, 30 partly right, 23 not bugs, 3 already fixed by the E7.5
  page-cache work, 3 unverifiable — plus 15 bugs the Haiku reviewers missed. Severities were mostly
  inflated, and both of Haiku's "top" items were wrong (the futex lost wakeup is not a bug; user memory
  after the lock only kills the process). The real top items: `rt_sigreturn` re-reads RIP and
  `fpstate` from user memory (an unprivileged kernel panic and a kernel-memory leak), `mm_write`
  ignores page protection (`CLONE_CHILD_SETTID` can change a read-only file), file descriptors used
  without a reference while a call sleeps, and `ftruncate` past EFS3's 4 GiB limit.
- No code changed; the fixes are for a later stage.

## Fast boot — 2026-11-29

Report: [`reports/e7-fast-boot.md`](reports/e7-fast-boot.md). The first fix sub-stage after the code
review, chosen by the project owner.

- Every boot used to run the kernel self-tests (memory, scheduler, `usertest` and the crash programs,
  `/apps/fstest`, `posixtest` dynamic and static), so opening the OS in VirtualBox meant waiting
  through them. Now they run only with the word `selftest` on the boot command line
  (`\OPALINE\CMDLINE.TXT`). A normal boot (`build/opaline.img`, `vm.py run`, `vm.py run vbox`) reaches
  the shell prompt in about 4 s in QEMU, against about 51 s before (measured twice each).
- A normal boot shows a short screen: the header, the memory line, ACPI, clock, disk and root file
  system, then `OpalineOS 0.7.0-e7 ready.`. With `selftest`, the boot is the old one: every
  informational line (`Hello, OpalineOS!`, the UTF-8 line, screen, kernel, RSDP, command line, GDT,
  timer, system calls), the `int3` check and all the self-test markers, ending in
  `Boot self-tests passed (OpalineOS 0.7.0-e7).`. The memory map still goes to the serial log, and
  `TEST_OK boot complete` is printed in both modes.
- `tools/vm.py` passes `selftest` (`SELFTEST`) in both boot tests, the 9 exception tests, `tty-echo`,
  `persistence` and both boots of every `powercut` point. `shell`, `python`, `repl` and `cpython` need
  only the shell and boot without it. The VirtualBox test boots its own disk (`build/vbox-test.img`),
  and gives the VM `opaline.vmdk` back at the end.
- Negative gate: with the `vm.py` change set aside, the QEMU boot test fails with 30 markers missing.
  Full suite: 18 of 18 `TEST_OK`.

### Correction — 2026-11-30

The fast-boot report said "fresh build", but the build was incremental; no test would have noticed a
kernel that ran the self-tests on every boot; and the normal boot had not been tried in VirtualBox.
Now `fast-boot` checks it in both emulators (with `selftest` forced on in `kernel/main.c`,
`qemu/fast-boot` fails), and a clean build was made and its image tested (see E7.6).

## E7.6 — `rt_sigreturn` double fetch — 2026-11-30

Report: [`reports/e7.6-sigreturn.md`](reports/e7.6-sigreturn.md). The first bug of the review's verified
priorities (5.8 and Part 5 Missed 2).

- `sys_rt_sigreturn` checked RIP, RSP and `fpstate` in user memory and then read them again, so a
  second thread could swap them: a kernel panic, or kernel memory in the XMM registers. The frame is
  now copied once, and only the copy is checked and used.
- `posixtest` races the call against a writer thread (4 new checks, 559). Negative gate in QEMU: without
  the fix both races show the bug, in 73 ms and 167 ms.
- The full suite (20 tests) had 17 passes and 3 failures on a host at 100% CPU: `no-execute`,
  `double-free` and `cpython` (`test_tarfile`) ran out of time. Repeated with the same limits, all three
  passed (the first two twice each). The load is the likely cause, not a proven one.
- Found while testing: a signal handler at a non-canonical address panics the kernel (fixed below).

### Follow-up — 2026-11-30

- A handler at or above `USER_TOP` is refused when the signal frame is built, and the process ends with
  SIGSEGV. Before, IRETQ loaded the address and faulted in ring 0: a panic from any program. SYSRET has
  the same hazard and is safe, because no code can be mapped in the last pages of user space.
- 7 new checks in `posixtest` (566). Negative gates: without the fix VirtualBox panics and QEMU fails
  three checks; with `mm_map` loosened QEMU fails the last-pages check.
- The full suite passed in a single run, 20 of 20, with no limit changed.

## E7.7 — `mm_write` and page protection — 2026-11-30

Report: [`reports/e7.7-mm-write.md`](reports/e7.7-mm-write.md). The second of the review's verified
priorities (3.F12), with 3.F10.

- `mm_write`, which `clone(CLONE_CHILD_SETTID)` used with an address chosen by the program, ignored the
  area's protection: with a read-only shared mapping of a file opened `O_RDONLY`, the child's id went into
  the file's page cache and, with the next writable sync, to the disk. It now writes only where the
  program could; the ELF loader alone may ignore the protection. The fork still works, as on Linux.
- `mm_map` itself refuses a writable shared mapping of a file without write permission. Only the kernel
  can reach that check, so the boot self-tests call it.
- 20 new checks in `posixtest` (586). Negative gates, QEMU and VirtualBox: without the `mm_write` fix 10
  checks fail, among them the file on the disk; without the `mm_map` fix the kernel self-test fails.
- The full suite passed in a single run, 20 of 20, with no limit changed.

## E7.8 — references to kernel objects — 2026-11-30

Report: [`reports/e7.8-references.md`](reports/e7.8-references.md). The third of the review's verified
priorities (M5.1, 3.F15, 5.4, 4.6), with M4.2.

- A call that used a descriptor had no reference to the open file: while it slept or was preempted, another
  thread's `close()` freed the file. Any program could panic the kernel with two threads and a pipe, and
  `mmap` could map another file. `get_file`, `get_sock`, `at_dir` and the new `process_cwd` give a reference
  under a per-process lock, which the compiler drops on every way out.
- `poll` and `select` keep their files while they wait, as Linux does; `readv` and the like use one file for
  the whole vector; `pipe2` and `socketpair` take both descriptors or none.
- `process_by_pid` gives a reference, and a process enters the list together with its first thread, so a
  failed `clone` frees nothing that anybody else holds. The same pattern was found and fixed in `fork` (the
  child used after it could be gone), `wait4`, `getppid`, `tgkill`, signal sending and `spawn`.
- 27 new checks in `posixtest` (613) and two kernel self-tests, one of which counts the files, sockets and
  processes left after `posixtest` (none). Negative gates in QEMU and VirtualBox, with the old code and, in
  QEMU, with the new code sabotaged in one place at a time.
- 3.F2 and 5.2 (user memory used after the lock) need a redesign: left as an open point for the owner.
- The full suite passed in a single run, 20 of 20, with no limit changed.

## E7.9 — EFS3 size limits — 2026-12-01

Report: [`reports/e7.9-efs3-limits.md`](reports/e7.9-efs3-limits.md). The fourth of the review's verified
priorities (7.1), with M7.2, 7.9, 7.12 and M7.1.

- An EFS3 file maps at most 4,299,210,752 bytes, but only `fallocate` knew it: any program could `ftruncate`
  a file past it, and cutting or deleting the file then read past a block in the kernel (a panic with
  `1 << 62`). `truncate`, `ftruncate` and every write now stop there with `EFBIG`, as on Linux; a write across
  it is cut. A file a kernel before E7.9 left bigger on a disk is seen as ending at the limit, and can be cut
  and deleted.
- Crafted images: `readdir` checks that a name fits its record; the superblock's areas must fit the disk and
  each other; a journal transaction may list at most 1020 blocks and write only inside the file system,
  outside the journal; a superblock from the journal is checked again. `tools/efs3.py` applies the same rules.
- `pwrite` and `fallocate` answer `EIO` after a disk error and keep `ENOSPC` for a full disk.
- 15 new checks in `posixtest` (628) and an EFS3 kernel self-test on a disk in memory. 35 negative gates, each
  failing in QEMU and in VirtualBox; on a real disk image the old kernel panics at `rm` of such a file.
- Full suite: 20 of 20 in a single run on the final code, the second; the first was 19 of 20, `test_tarfile`
  not done in 2700 s with every other test passing. Run alone and back to back on the same host, `test_tarfile`
  took 1980 s on E7.9 and 2005 s on E7.8: the change does not slow it; why the first run passed the limit is
  not known.

## E7.10 — sleeping with interrupts off — 2026-12-02

Report: [`reports/e7.10-irq-sleep.md`](reports/e7.10-irq-sleep.md). The fifth of the review's verified
priorities: 2.9, 9.2 and M5.3.

- `TCSETS` copied the program's terminal settings under the console lock, and `getrandom` wrote up to 32 MiB
  under the generator's lock, both with interrupts off. Another thread that unmapped the page in between made
  the copy fault there, and `kernel_user_fault` served the fault, taking `mm->lock`, a mutex that can sleep:
  a hang of the whole machine was possible. Seen in the gates: the terminal set to all zeros by any program,
  and `getrandom` keeping interrupts off for its whole length (16 s for 8 MiB in VirtualBox).
- Both copies now happen with the lock released (`getrandom` 64 bytes at a time); a `TCSETS` whose copy
  faulted (the process is ending) leaves the terminal alone. A fault on user memory taken with interrupts off
  is no longer served: the kernel panics, naming the cause, as Linux oopses on such a bug. The whole kernel was
  searched for the pattern; these were the only two.
- 3 new checks in `posixtest` (631) and a new boot test, `irq-fault` (`test=irqfault`): the suite has 21
  tests. Negative gates in QEMU and VirtualBox, with varied yields at the racy points and without them.
- Found by reading, not in the review: EFS3 copies user memory under its file-system mutex; a fault there that
  reads a file of the same file system would take the mutex again. An open point for the owner.
- Full suite: 21 of 21 in a single run on the final code (1 h 41 min; `test_tarfile` 2148 s).

## E7.16 — memory — 2026-12-05

Report: [`reports/e7.16-memory.md`](reports/e7.16-memory.md). Findings 3.F4 and 3.F7 (the review's verified
priority "bound the page-cache index by the file size, stop scanning from page 0"), 3.F9, 3.F13, 3.F5 and 3.F6.
Done in a worktree of its own (branch `e7.16-memory`), beside E7.14.

- `alloc_run` searches for a run of pages from where the last one ended and wraps once (next fit), testing a
  whole bitmap word at a time where it can; it searched from page 0 bit by bit, with interrupts off.
- A file's page cache grows its index only up to the file's size; a page past the end is a private zero page
  (Linux sends `SIGBUS`). A mapping 1 TiB past the end asked for a 2 GiB array.
- A file's shared pages are mapped read-only until written; the write fault marks the page dirty, and a sync
  writes only dirty pages. The marks stay until the last shared mapping goes (no reverse map to write-protect
  other address spaces again). `msync` writes without `mm->lock`.
- Freed kernel stack ranges go on a list and are reused by the next stack of the same size.
- `kmalloc` gives `NULL` for a size whose header and rounding would wrap.
- Freed small objects wait in a quarantine of the last 64 frees, still marked free, so a stale pointer freed
  again is caught for at least 64 frees; large blocks are not quarantined.
- Six new checks in the boot self-tests (memory and user space; the page-cache checks use a file of their own in
  memory that counts its writes). `posixtest` 640, unchanged. Six negative gates in QEMU, one per fix, each failing its own check; the fixed code passes `qemu/boot` and `vbox/boot` (one QEMU run first lost E7.10's getrandom timing check, as in E7.12; the next passed).
- Full suite: **20 of 21** in the joint run on `main` (`04d5c8c`, 2026-12-05, E7.12, E7.16 and E7.14 merged): only `powercut` failed, on E7.10's timing check "another thread runs during a long getrandom" in one of its 40 boots, with the host at 93% CPU (a game client open). Run alone right after on an idle host, `powercut` passed (1651 s, 40 boots, `posixtest` 655 checks with 0 failures in each). `cpython` 1495 s, 41 modules, `test_tarfile` 659 s.

## E7.12 — sockets — 2026-12-04

Report: [`reports/e7.12-sockets.md`](reports/e7.12-sockets.md). Findings 5.3 (the sixth of the review's verified
priorities), 8.1 (in the eleventh) and 8.2. E8's compositor will likely pass window buffers over unix sockets
with `SCM_RIGHTS`, so this path had to be solid first.

- `get_sockaddr` cut the address length to 32 bits for its check but used all 64 for `user_ok` and the copy
  into a 133-byte stack buffer; `bind` with `2^32 + n` failed with `EFAULT` where Linux binds `n` bytes. The
  length is now an `int` everywhere, and `sendto` with an `int` length 0 sends to the peer, as on Linux. The
  other socket length paths were read and are right.
- Descriptors in flight are counted per socket and per user (the sender's real uid). A non-root user with
  more than `RLIMIT_NOFILE` (256) in flight gets `ETOOMANYREFS`, as Linux's `too_many_unix_fds`. A message's
  array of descriptors has room for what was sent (it was 2 KiB each).
- `unix_gc`, Linux's collector algorithm (until 6.9), finds the sockets whose files only messages in
  unreachable queues hold (a listener's pending connections included) and frees those queues. It runs at the
  release of any socket while some are in flight, and before a send over the limit.
- 9 new checks in `posixtest` (640). Eight negative gates in QEMU and VirtualBox, one per part of the fixes;
  the one for reachable sockets first passed (its check had nothing in the queue it would wrongly free) and the
  check was made stronger.
- Full suite: **20 of 21** in the joint run on `main` (`04d5c8c`, 2026-12-05, E7.12, E7.16 and E7.14 merged): only `powercut` failed, on E7.10's timing check "another thread runs during a long getrandom" in one of its 40 boots, with the host at 93% CPU (a game client open). Run alone right after on an idle host, `powercut` passed (1651 s, 40 boots, `posixtest` 655 checks with 0 failures in each). `cpython` 1495 s, 41 modules, `test_tarfile` 659 s. Before that, two runs here failed only on time limits and timing checks on a host at 100% CPU (19 of 21, then 17 of 21; `test_tarfile` past 2700 s in both); no socket check failed.

## E7.14 — the VFS — 2026-12-05

Report: [`reports/e7.14-vfs.md`](reports/e7.14-vfs.md). Findings 6.4 (the ninth of the review's verified
priorities), 6.2, 6.3, 6.5, 6.10, 6.11, 6.12, 6.13 and M6.1, and the open point of E7.10 that the project owner
placed here. Done in its own worktree (branch `e7.14-vfs`, from E7.12's `a1dafba`), in parallel with E7.16; not
merged into `main` yet.

- **Offsets and appends** (6.4): `struct file` has an offset lock (`read`, `write`, `lseek` and `preadv2`/`pwritev2`
  at -1 of a regular file hold it) and `struct vnode` an inode lock, held by a write of a regular file from the look
  at the size for `O_APPEND` to the end, as Linux's `f_pos_lock` and `i_rwsem`.
- **Directory changes** (6.13): the inode lock of the directory is held from the permission, sticky-bit and busy
  checks to the change (create, `mkdir`, `mknod`, `bind`, `unlink`, `rmdir`, `symlink`, `link`, `rename` with both
  directories in address order), and `chmod`/`chown` hold the lock of what they change.
- **Smaller ones**: `..` of `/dev/shm` is `/dev` (6.2); renaming a mount point or the root is `EBUSY` (6.3); `O_TRUNC`
  truncates with `O_RDONLY` (6.10); a pipe read allocates what is there, after waiting (6.11); a pipe or FIFO open
  with no memory leaves nothing behind (6.12, M6.1).
- **NFC** (6.5): the whole of UAX #15 (decomposition, canonical order, composition with blocking, Hangul);
  `tools/gen_nfc.py` makes the tables (all of Unicode 16.0, as Python's, which `tools/efs3.py` uses) and 408 test
  names for the EFS3 self-test.
- **EFS3's copies** (E7.10's open point): reads and writes go through a kernel buffer of up to 256 KiB, one locked
  step per piece, and the copy to or from the program happens with no lock held.
- 15 new checks in `posixtest` (655) and 4 new steps in the EFS3 self-test. Nine negative gates in QEMU, one per
  fix (the `O_APPEND` and sticky-bit races with a temporary yield at the racy point, as E7.10's); two of the checks
  were made stronger when their gates first passed. `qemu/boot`, `vbox/boot` (402 s), `shell`, `persistence` and
  `python` pass on the final code.
- Full suite: **20 of 21** in the joint run on `main` (`04d5c8c`, 2026-12-05, E7.12, E7.16 and E7.14 merged): only `powercut` failed, on E7.10's timing check "another thread runs during a long getrandom" in one of its 40 boots, with the host at 93% CPU (a game client open). Run alone right after on an idle host, `powercut` passed (1651 s, 40 boots, `posixtest` 655 checks with 0 failures in each). `cpython` 1495 s, 41 modules, `test_tarfile` 659 s.

## Joint full suite of E7.12, E7.16 and E7.14 — 2026-12-05

- E7.16 and E7.14 were made in parallel, each in its own worktree and branch cut from E7.12's commit `a1dafba`, with a
  lock file so that only one of them used a VM at a time; the project owner moved the full suite to one run with all three.
- Merge: E7.16 fast-forward (`05b0196`), E7.14 merged (`22d24a9`); only the documents conflicted, both sides kept;
  progress table fixed in `04d5c8c`.
- Full suite on `04d5c8c`: **20 of 21**. `powercut` failed in one of its 40 boots on E7.10's "another thread runs
  during a long getrandom" with the host at 93% CPU (a game client open); every other check of that boot passed. Run
  alone right after on an idle host, `powercut` passed (1651 s, `posixtest` 655 checks with 0 failures in each boot).
  `cpython` 1495 s, 41 modules, `test_tarfile` 659 s; `vbox/boot` 348 s.
- New open point: that timing check fails on a loaded host (seen in E7.12, E7.16 and here); not a kernel bug.

## E8 plan — 2026-12-05

- The project owner asked to see what E8 requires before any code. Read `project.md`, `opaline-relief.md`,
  the reports and the code; found nine gaps between the documents and the code (the client–compositor
  transport described three ways, `/dev/shm` on disk and no `memfd_create`, no I/O APIC, a keyboard with no
  event layer, AVX the kernel cannot save, how to measure 60 fps, the rasterizer left open, missing `vm.py`
  helpers, the dark theme still listed as open).
- Owner's decisions: unix socket + `memfd` + our own protocol (syscalls and real Wayland set aside); **our own
  font rasterizer** (FreeType and stb_truetype set aside); static Inter 400/600 with Noto Sans Symbols 2 and
  Noto Sans Math; the other proposals as recommended (evdev input, shared layout files, app-drawn title bar
  moved by the compositor, a LGPL drawing library in `system/render/`, compositor started from the shell,
  PS/2 mouse, SSE2, animations in E9).
- Recorded in `project.md` (3.1, 3.2, 4.4, 5, new 5.1 and 5.2, 7.3, 7.4, 9, 10.2, decision log) and
  `opaline-relief.md` (§1, §17.4, §22). Plan and alternatives in [`reports/e8-plan.md`](reports/e8-plan.md).
- Left for the owner in `project.md` 3.2: whether E8 starts now with four E7.17 findings (8.6, 2.7, 2.8, 2.10)
  folded into E8.1, and the new deadline of 3.F2 and 5.2. No code changed. Pushed as `7f1ab4a` (the push
  also carried `dc5b755`, the earlier push-date commit that was still local).
- Same day: the owner decided that **E8 starts now**, with those four findings in E8.1 (`project.md` 3.2 and
  decision log, [`reports/e7-substages.md`](reports/e7-substages.md)). The recommended deadline of 3.F2 and 5.2
  changed from "before E13" to "**before E11**": E11's TCP/IP stack adds many user-memory copies, and E12's
  musllinux binaries expect Linux's `EFAULT`; real hardware has nothing to do with it. The owner accepted it
  the same day: 3.F2 and 5.2 go **before E11**, as a sub-stage of its own.

## Shell help and the version — 2026-12-06

Report: [`reports/shell-help-version.md`](reports/shell-help-version.md).

- The project owner asked whether `help` listed every command, and whether `0.7.0-e7` was right. It listed only
  the built-ins (not `exec`, `sh -c` or the `;`, `&&`, `||` operators) and none of the installed programs; and
  `uname` still answered `0.6.2-se2`, from SE2.
- `help` now prints six topics (files and folders, variables, running programs, installed programs, writing command
  lines, keys), one command per line, with colors (titles in yellow, commands in cyan) and the descriptions in one
  column; a program is listed only if it is installed. On the terminal it stops at each screenful (the console keeps
  no lines that scroll off the top), breaking pages between topics; `help TOPIC` prints one topic; redirected to a
  file it is plain text.
- The owner decided that every sub-stage changes the version (`project.md` 5.2): `MAJOR.MINOR.0-eSTAGE[.SUB]`, now
  `0.8.0-e8.3`. It lives in `kernel/include/opaline/version.h`; the boot, `uname` and `help` show it.
- Checked in QEMU: screenshots of the pages and of `help keys lines`, `help > FILE` without escape codes, `help
  nosuch` with code 1, Python's `os.uname().release` = `0.8.0-e8.3`; `fast-boot`, `tty-echo`, `shell` and `layouts`
  pass. The VM's disk (`build/opaline.img`) was rebuilt and `vbox/fast-boot` passed.

## E8.3 — `/dev/fb0`, the console giving the screen up and back, `memfd_create` — 2026-12-06

Report: [`reports/e8.3-framebuffer.md`](reports/e8.3-framebuffer.md). The third sub-stage of E8. Done in a worktree of its own
(branch `claude/e8-3-framebuffer-9bc7ee`), from a session started by the E8 plan session.

- Memory: `struct memobj` gained a size (`bounded`, `size`) and a device kind (`devphys`); the vnode op `mmap` gives
  the object a mapping shows (memory files, devices). `memfd_create` (`kernel/fs/memfd.c`) is a `VN_FILE` over an
  anonymous object; its pages are read, written, resized and mapped through the same object; a size over 1 GiB is
  `EFBIG`; a shrink frees what nobody maps and zeroes what a mapping holds. Device pages (`VMM_DEVICE`, a software
  page-table bit) have no reference count: `vmm_unmap_in` and `vmm_destroy_address_space` skip them.
- `/dev/fb0` (`kernel/dev/fbdev.c`): `FBIOGET_VSCREENINFO`/`FSCREENINFO`, mode 0600, `MAP_SHARED` write-combining;
  `MAP_PRIVATE` is `ENODEV`, a mapping past `smem_len` `EINVAL`; no `read`/`write`.
- Console: `KD_GRAPHICS` makes the console draw into a buffer the size of the screen (`fb_shadow_enter`), so what it writes
  meanwhile is kept; `KD_TEXT` puts it on the screen. The process that took the screen gives it back when it ends
  (`process_finish`), however it ends; a panic takes it back first. Both were the project owner's choice when asked.
- Tests: `fbtest paint|leak|hold` and `qemu/framebuffer` / `vbox/framebuffer` (the screen is exactly the picture, twice;
  the console's rows are the same pixels after; the line written while the screen was taken is on it); `test_memfd` in
  `posixtest` (`fork`, `SCM_RIGHTS`, the size bound, `/dev/fb0`). Negative gates: no copy for the console, no hand-back
  when the owner ends, no size bound, a device page given back to the allocator.
- Found on the way: a `pread` of 4096 bytes into a 64-byte buffer in the new test smashed `main`'s saved registers (the
  crash showed only after the last line, at the final `printf`); fixed in the test.

## E8.2 — keyboard layouts — 2026-12-06

Report: [`reports/e8.2-layouts.md`](reports/e8.2-layouts.md). The second sub-stage of E8. Done in a worktree of its own
(branch `claude/e8-2-layouts-3f17c3`), from the session that did E8.1.

- Data: `assets/keymaps/{us,us-intl,abnt2}.keymap` and `dead-keys.txt`, format in its `README.md`; four levels per key
  (plain, Shift, AltGr, AltGr+Shift), a `caps` flag, dead keys with the layout's own spacing character (`'` in
  US-International, `´` in ABNT2) and shared combinations (112, from Unicode composition, plus acute `c` = `ç`).
- Build: `tools/gen_keymaps.py` checks the files and writes `build/gen/keymaps.c`, which `tools/build.py` compiles
  into the kernel; changing a data file rebuilds it (a removed combination makes the boot self-test panic).
- Kernel: `kernel/dev/keymap.c` (key + modifiers to UTF-8, dead key state, `keymap=` on the command line, a boot
  self-test of 22 cases), `keyboard.c` uses it, terminal ioctls `TIOC_KEYMAP_SET/GET/LIST` and `/apps/loadkeys`.
  The project owner chose this way of picking the layout (and US as the default) when asked.
- Found on the way: musl passes `_IOR` requests sign-extended and `sys_ioctl` compared them as 64 bits (now an
  unsigned int, as Linux); the line editor inserted a multibyte character a byte at a time, redrawing the rest of the
  line after half of it (now whole; serial-only echo counts a character as one cell).
- Tests: `kbdtest` prints the bytes it receives; `qemu/layouts` (edits of lines with `ç` compared pixel by pixel,
  then ABNT2, US-International and US typed into `kbdtest`, switching with `loadkeys`) and `vbox/layouts` (scan
  codes). Negative gates: byte-wise insertion back (the screen compare failed), the ioctl truncation removed (`loadkeys`
  failed), a combination removed from the data (the boot self-test panicked).

## The VirtualBox VM after a worktree run — 2026-12-06

Report: [`reports/vbox-shared-vm.md`](reports/vbox-shared-vm.md).

- The project owner could not start the VirtualBox VM after E8.1: `VERR_PATH_NOT_FOUND` on the `opaline.vmdk` of
  E8.1's worktree. The full suite had run there, every VirtualBox test leaves the VM on the disk and serial log
  of the checkout that runs it, and the worktree had been removed after the merge.
- Repaired by hand (`main` rebuilt, `vbox/fast-boot` from it, the stale disk unregistered). Then `vbox_test` and
  `vbox_input_test` save the VM's disk and serial log before a test and put them back after it, unless they no
  longer exist; `vm.py run vbox` still points the VM at its own checkout.
- From a scratch worktree, `vbox/fast-boot` and `vbox/input` passed and left the VM on the main checkout; with the
  fix set aside, the VM stayed on the worktree. With the worktree removed, a run from `main` left the VM on
  `main`. `vbox/boot` from `main` (its own test disk) passed and left the VM on `main`.

## E8.1 — input in the kernel — 2026-12-05

Report: [`reports/e8.1-input.md`](reports/e8.1-input.md). The first sub-stage of E8 ([`reports/e8-plan.md`](reports/e8-plan.md)),
with findings 8.6, 2.7, 2.8 and 2.10 moved in from E7.17. Done in a worktree of its own (branch `e8.1-input`); the
test program and the QEMU input test were written first, on a branch of their own (`e8.1-test`), and merged in.

- ACPI: the RSDP and every table are checked before use (signature, length, checksum); a bad table is ignored
  with one serial line, and a length below the header no longer underflows the entry count (2.7, 2.8). The MADT
  gives the I/O APIC and the ISA overrides.
- The I/O APIC routes IRQ 1 (keyboard) and IRQ 12 (mouse) to vectors 0x21 and 0x2C; the legacy PIC stays masked.
  A boot self-test, `TEST_OK E8 interrupts`, sends itself an interrupt through the I/O APIC.
- `cpu_enable_sse` sets the CR0 and CR4 bits for SSE itself instead of trusting the firmware (2.10). No emulator
  here pins it: OVMF and VirtualBox's firmware already set them.
- PS/2: one handler drains the i8042 into rings, with every wait bounded (50 ms) and the drain bounded (8.6); a
  kernel thread `ps2` decodes, and also polls every 10 ms. A machine without an i8042 boots (`qemu/no-i8042`).
  The mouse is an IntelliMouse (wheel) when it answers the knock.
- evdev: `/dev/input/event0` and `event1`, Linux's `struct input_event`, a queue per open, events seen only after
  their `SYN_REPORT`, the ioctls libevdev asks for, `EVIOCGRAB`, mode 0600 root.
- The text terminal, changes the project owner accepted: Caps Lock toggles only on a press (not on repeat), the two
  Shifts count apart, and while a program holds `EVIOCGRAB` no key reaches the terminal, as on Linux.
- Tests: `inputtest` and the `input` session tests in QEMU (keys, mouse moves, buttons, wheel) and VirtualBox
  (keys), `qemu/no-i8042`, new ACPI cases in the boot self-test; `vm.py test --only` runs some tests of a group.
  Negative gates for each fix, among them the grab (without it, `inputtest: tty received keys during the grab`).
- Two fresh reviews, both "pass with minor items"; two fix rounds. Open: the mouse name and wheel are reported
  for a mouse without a wheel, `lseek` on evdev is not `ESPIPE`, a missed `ps2` wakeup on several CPUs (E13) costs
  the 10 ms poll, and the VirtualBox test has no mouse row.
- Full suite: **24 of 24** in a single run (`701bc89`, 2026-12-06), about 78 min of tests: `powercut` 1593 s,
  `cpython` 1353 s (41 modules, `test_tarfile` 614 s), `qemu/input` 21 s, `vbox/input` 17 s.

## E7.11 — the EFS3 journal and errors — 2026-12-03

Report: [`reports/e7.11-journal.md`](reports/e7.11-journal.md). The seventh of the review's verified
priorities: 6.1, 7.10, 7.2, 7.3, 7.11, 7.5 and 7.6, and the two open points of E7.9 placed here.

- A commit and the replay at mount ignored what the disk answered: a failed write or flush still marked the
  transaction done, so it was never repaired, and the call returned 0; a journal that could not be read was
  taken for an empty one. Now every result is checked. A failure before the commit block drops the
  transaction; one at or after it keeps the transaction for the next mount, never marked done. Either way the
  call returns `EIO` and the file system refuses every change until it is mounted again (as ext4 does with
  `errors=remount-ro`). A replay that cannot finish fails the mount.
- An operation that fails, or during which a metadata read fails, drops its whole transaction; a read error
  wins as `EIO` (creating a file answered `ENOSPC`). Seen in the gates: a name added to a full directory left
  an indirect block allocated for nothing, and a directory move whose `..` record was corrupt committed. The
  hand-written clean-ups in `do_create` and `do_symlink` are gone, and `symlink` no longer allocates after
  staging.
- A cut stages the tail of its last block with the transaction (it zeroed it on the disk first). A deletion
  whose list of freed blocks cannot grow fails with `ENOMEM` (it freed at once).
- Block numbers from inodes and indirect blocks outside the data area are never read, written or freed: `EIO`,
  and the file can still be deleted. Seen in the gates: a write overwrote the inode bitmap, a deletion cleared
  metadata bits, and a crafted bitmap panicked `alloc_block`.
- Found here: a new block whose zeroing write failed was used with its old content (a write reached the root
  directory), and an unreadable indirect block read as a hole.
- `posixtest` unchanged (631): none of this can be caused from a program. Seven new parts in the EFS3 kernel
  self-test, whose disk in memory now also fails flushes and a read after N good ones. Negative gates in QEMU
  and VirtualBox. `tools/efs3.py` judged and left unchanged (a `struct.error` on a pointer past the image, for
  E7.19).
- Full suite: 21 of 21 in a single run on the final code (about 1 h 45 min, nothing else running; 41 CPython modules pass, `test_tarfile` 2164 s; `powercut` 1719 s).

## `posixtest` typed in the shell — 2026-12-03

Report: [`reports/e7-posixtest-shell.md`](reports/e7-posixtest-shell.md).

- The project owner typed `posixtest` in the shell (VirtualBox) and got 18 failures; reproduced in QEMU on a
  fresh disk. None was a kernel bug: the test had only run at boot, as `/apps/posixtest` and a session leader.
- 17 failures: the checks that run the program again used `argv[0]`, which the shell passes as the bare name
  `posixtest` (`ENOENT`). `posixtest` now takes its path from `AT_EXECFN` and makes it absolute.
- 1 failure: the terminal takeover checks need `posixtest` to lead its session (`TIOCSCTTY`, `EPERM` as on
  Linux), and the first of them took the shell's terminal away. They now run only in a session leader, as at
  boot, and say so otherwise.
- Typed in the shell: 629 checks, 0 failures; at boot: 631, as before. The suite's `shell` test now types
  `posixtest` and fails on any failure; negative gates in QEMU (17 and 1 failures with each fix set aside).
- Full suite: 21 of 21 in a single run on the final code (about 1 h 44 min, nothing else running; 41 CPython modules pass, `test_tarfile` 2203 s, `powercut` 1608 s, `shell` 96 s with `posixtest`); the `kernel/`, `tests/` and `tools/` diff was the same before and after.

## Open points placed — 2026-12-03

- The project owner placed three open points that E7.9 and E7.10 found outside the review: block numbers in
  inodes and indirect blocks not checked against the data area, and `ENOSPC` after a read error when a file is
  created, in E7.11 (the EFS3 journal, same code); EFS3's copies of user memory under its mutex, which a fault
  can turn into a panic, in E7.14 (VFS). 3.F2 and 5.2 stay open until the end of E7. Recorded in
  [`reports/e7-substages.md`](reports/e7-substages.md). No code changed.

## E7 sub-stages report — 2026-11-30

- [`reports/e7-substages.md`](reports/e7-substages.md), asked for by the project owner: E7.1 to E7.5, the
  fast boot, E7.6, and the pending E7.7 to E7.19 with the review findings of each. **Every new sub-stage
  updates it in its own commit.**
- Writing it showed that the sub-stage list leaves out 16 of the review's 120 real bugs, all rated low.
  They were listed there, and the project owner had them put in the suggested sub-stages the same day
  (E7.8, E7.9, E7.11, E7.13 to E7.17 and E7.19). No code changed.

## Documentation — 2026-11-28

- This history file created (`history.md`), then translated to English.
- Stage reports moved into [`reports/`](reports/) as Markdown files in English (SE4 and E7); future
  reports are written there, in English. The earlier Portuguese copies in Claude Docs were deleted
  at the project owner's request.
