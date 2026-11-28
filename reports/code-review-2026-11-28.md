# OpalineOS — full code review (E0 to E7.5), 2026-11-28

Status: **analysis only, no code changed.** This report is the input for a later, deeper review by an
Opus 5.5 reviewer, who will verify each part on its own.

## How this review was done

- **Scope:** everything written from E0 to the current point of E7.5, on `main` at `0fe62de`. The two
  branches being worked on at the time (`fix-subprocess`, `fix-tarfile`) were not included.
- **Reviewers:** ten Haiku 5.5 subagents acting as senior code analysts, read-only, one part of the code
  each, with no contact between them. Each reported findings with `file:line`, a concrete failure
  scenario, severity, category and confidence, plus the areas it checked and found sound and where a
  deeper reviewer should start.
- **Orchestrator:** Opus 5.5 consolidated the ten reports into this document. Three findings were spot-checked
  in the code and confirmed (1.1 `renameat2`, 9.1 failed `exec` powers the machine off, 9.2 `TCSETS`
  copies user memory under the console lock). **Every other finding is the reviewer's reading and is
  unverified**; line numbers marked `~` are approximate.
- **Limits:** most reviewers read their part selectively (they say what they did not read, listed under
  each part). Nothing was built or run, so no finding has a reproducer yet.

## Summary

| Part | Area | Critical | High | Medium | Low | Reviewer's verdict |
| --- | --- | --- | --- | --- | --- | --- |
| 1 | Boot and build tooling | 0 | 1 | 3 | 8 | merge-ready after fixes |
| 2 | Architecture, console, ACPI, RTC | 0 | 0 | 3 | 9 | merge-ready after fixes |
| 3 | Memory management | 0 | 2 | 6 | 7 | not merge-ready |
| 4 | Processes and scheduler | 0 | 2 | 2 | 6 | not merge-ready |
| 5 | System calls and signals | 0 | 2 | 5 | 8 | not merge-ready |
| 6 | VFS, pipes, devfs, block | 0 | 1 | 4 | 8 | merge-ready after fixes |
| 7 | EFS3 and `efs3.py` | 0 | 2 | 6 | 4 | not merge-ready |
| 8 | AF_UNIX sockets and drivers | 0 | 3 | 3 | 8 | not merge-ready |
| 9 | Terminal, shell, user space | 0 | 2 | 3 | 11 | merge-ready after fixes |
| 10 | Tests and VM tooling | 0 | 0 | 5 | 10 | merge-ready after fixes |

No reviewer rated anything critical. The privilege boundary (SYSCALL/SYSRET/IRETQ entry and exit,
`sigreturn` flag masking), the EFS3 journal's commit order and checksum, and the VFS path walk were
each checked and found sound.

## Priorities for the deeper review

These are the findings that are most likely to be real and harmful, or that several reviewers reached
from different directions. Start here.

1. **User memory used after a blocking wait or with the mm lock released** (3.F2, 5.2, 5.13, 2.9, 9.2).
   `mm_user_access` validates and faults in user pages, then drops `mm->lock`; the kernel later reads or
   writes the user pointer directly — sometimes after sleeping (pipe/socket reads, `wait4`, `waitid`,
   `select`), sometimes with interrupts off (`TCSETS` under the console lock, confirmed). A sibling
   thread sharing the address space can `munmap` the range in between. Decide the rule (copy through
   kernel buffers after the wait and re-validate, or fault-safe user copies) and audit every caller.
2. **Lost futex wakeup** (4.1). A waiter that timed out or was interrupted stays on the futex list until
   it runs; a `FUTEX_WAKE` in that window is consumed by it and a real waiter sleeps forever. Plausible
   cause of intermittent hangs in threaded programs (CPython uses futex-based locks).
3. **Truncation and the page cache** (3.F1). `ftruncate` does not drop cached pages of a shared mapping
   past the new end, so stale data reappears in reads and is written back into holes.
4. **EFS3 transactions that commit after a failure** (7.2, 7.3, 7.4, 7.5, 7.6). Operations that fail
   after staging changes still commit (rename can lose the destination on ENOSPC); a size beyond the
   mappable maximum reaches out-of-bounds reads (7.1); truncation zeroes bytes before its commit.
5. **SCM_RIGHTS lifetime** (8.1, 8.2). Descriptors passed in a cycle are never freed (no garbage
   collector), and descriptors in flight are not accounted, so one process can pin hundreds of
   thousands of file references.
6. **Process exit and stop** (4.2, 4.3, 4.4). A process exiting while a sibling thread is stopped never
   finishes, so its parent's `wait4` hangs — relevant to the `test_subprocess` hang only if the child is
   multi-threaded; the vfork parent and the de-threading `execve` sleep without being killable.
7. **`getrandom` is not cryptographic** (5.1). Output is a linear generator seeded from the TSC
   (RDRAND mixed in only when present); CPython uses it for hash seeds and `secrets`.
8. **AHCI command timeout** (8.3). A timed-out command is not aborted, so the device may later DMA into
   a freed buffer.
9. **A failed `exec` in the shell powers the machine off** (9.1, confirmed).
10. **Build can silently use wrong inputs** (1.1, 1.4). musl's source is reused after an interrupted
    extraction or failed patch; changed compiler flags do not rebuild musl and CPython objects.

## Findings by part

Format: `file:line` — claim — scenario — severity — confidence.

### Part 1 — Boot and build tooling

Files: `boot/efi/**`, `tools/mkimage.py`, `tools/build.py`, `tools/ports/{musl,zlib,sqlite,libffi,cpython}.py`.
Not read in depth: `cpython.py` module jobs, freezing, link, `install_stdlib`, `gen_sysconfigdata`.

| # | Location | Claim and scenario | Sev. | Conf. |
| --- | --- | --- | --- | --- |
| 1.1 | `tools/ports/musl.py:63-81` | `fetch_source()` returns early when the source folder exists; there is no completion marker (zlib and libffi have one). After an interrupted extraction or a failed patch, the next build compiles libc from partial or unpatched source with no error. | high | high |
| 1.2 | `boot/efi/main.c:375, 391-392` | `MAX_REGIONS=512`: inserts are silently dropped when full, and `carve` shrinks a region before inserting its remainder, so RAM can disappear from `boot_info`. | medium | medium-high |
| 1.3 | `boot/efi/main.c:334, 547-549` | Identity and higher-half maps of the first 4 GiB use write-back 2 MiB pages, including LAPIC/IOAPIC/PCI MMIO; a real bug only if the kernel touches MMIO through them without its own uncached mapping. | medium | medium |
| 1.4 | `tools/ports/cpython.py:~285`, `musl.py:147` | Objects are up to date by source time only (CPython also checks `pyconfig.h`); compiler flags, include paths and generated headers are not tracked, so edited flags leave stale objects and mixed ABIs. | medium | high |
| 1.5 | `tools/build.py:342-349` | Kernel `.asm` staleness ignores `%include` (none used today). | low | high |
| 1.6 | `tools/build.py:136` | `obj_path()` maps `/`, `.` and `_` to `_`, so `a_b.c` and `a/b.c` would share an object (no collision today). | low | high |
| 1.7 | `tools/mkimage.py:108, 152-159` | FAT timestamps use the current time, so images are not byte-reproducible. | low | high |
| 1.8 | `tools/build.py:189-191` | `POSIX_CFLAGS` has `-nostdinc` without clang's resource directory; would break if a test included `stdarg.h` directly. | low-medium | low |
| 1.9 | `tools/ports/sqlite.py:64-65` | An existing `sqlite3.c` is reused with no completion marker, even if a previous unzip was cut short. | low | medium |
| 1.10 | `boot/efi/main.c:209-225` | The bootloader's ELF loader does not check program headers against the file size or reject `filesz > memsz` (input is our own build output). | low | high |
| 1.11 | `boot/efi/main.c:547-550` | Boot page tables map everything RWX until the kernel's own tables take over (design choice). | low | high |
| 1.12 | `tools/ports/zlib.py:100`, `libffi.py:144` | Staleness tracks the `.c` file and a few headers only (pinned sources make this latent). | low | medium |

Sound: GPT/FAT32 image layout and CRCs; `ExitBootServices` handling (fresh map key, one retry, no
allocation in between); EFI structure layouts; C dependency files and relinking; `-Werror` everywhere;
SHA-256 checked before extraction on every download path, `tarfile` `filter="data"`; `pyconfig.h` values
consistent with musl and the kernel.

Start with: the musl completion marker; whether the kernel remaps MMIO below 4 GiB as uncached (decides
1.3); a full pass over `cpython.py`'s stdlib install and `_sysconfigdata` generation.

### Part 2 — Architecture, console, ACPI, RTC

Files: `kernel/arch/x86_64/**`, `kernel/main.c`, `kernel/console.c`, `kernel/dev/{fb,acpi,rtc}.c`.

| # | Location | Claim and scenario | Sev. | Conf. |
| --- | --- | --- | --- | --- |
| 2.1 | `kernel/console.c:427-430, 486-490` | Any non-ASCII byte cancels an escape sequence, so `ESC ] 0 ; Ação BEL` prints the rest of the title on screen. | medium | high |
| 2.2 | `kernel/console.c:466-481` | Every codepoint advances one cell (no character width): CJK (2 cells) and combining marks (0) make the console's column differ from the REPL's, and later cursor edits hit the wrong cells. | medium | high (code) |
| 2.9 | `kernel/arch/x86_64/idt.c:68-94` | `kernel_user_fault` takes a mutex and runs `mm_fault`, then always executes `cli`, whatever the faulting context's interrupt state; a kernel path that touches user memory with interrupts off can block with interrupts off (see 9.2). | medium if reachable | low |
| 2.3 | `kernel/dev/rtc.c:95-100` | Setting the clock to a time earlier than the uptime sets the boot epoch to 0, so the wall clock reads the uptime instead. | low | high |
| 2.4 | `kernel/arch/x86_64/idt.c:51, 96-126` | NMI and #MC have no dedicated handling: a user-mode NMI kills the running process with SIGSEGV; a kernel-mode one panics. | low | medium |
| 2.5 | `kernel/arch/x86_64/idt.c:35-45` | All gates have DPL 0, so a user `int3` raises #GP (SIGSEGV) instead of SIGTRAP. | low | high |
| 2.6 | `kernel/dev/rtc.c:22-25` | CMOS access leaves bit 7 of port 0x70 set, so NMIs stay masked after boot. | low | high |
| 2.7 | `kernel/dev/acpi.c:58-63, 125-126` | RSDT/XSDT length trusted without checksum or minimum length (an underflow gives a huge entry count); `map()` results not checked for NULL. | low | high |
| 2.8 | `kernel/dev/acpi.c:86-87, 113-120` | DSDT length subtraction unchecked and FADT fields read without checking its length (out-of-bounds read at boot on bad firmware). | low | high |
| 2.10 | `kernel/sched/sched.c:143-144` | Nothing sets CR4.OSFXSR/OSXMMEXCPT or CR0.EM/MP; the kernel relies on the firmware having done it. | low | medium |
| 2.11 | `kernel/console.c:179-187` | Font tables not bounds-checked; a zero cell width divides by zero (trusted file). | low | high |
| 2.12 | `kernel/arch/x86_64/apic.c:71-86` | Timer calibration can poll the PIT up to 100 million times before giving up. | low | low |

Sound: SYSCALL entry/exit (STAR selectors, frame layout, alignment, SYSRET vs IRETQ, swapgs window with
NMI on its own stack), FMASK `0x44700`, GDT/TSS/IST, interrupt stubs, `sigreturn` RFLAGS/RIP/RSP/MXCSR
checks, initial user frame, APIC calibration method, boot order, framebuffer moves and clamps, CSI
parameter bounds, scrolling, deferred wrap, UTF-8 decoding, RTC reading.

Start with: whether any caller faults on user memory with interrupts off (2.9 with 9.2); the console's
OSC and wide-character handling against the REPL tests; ACPI length checks.

### Part 3 — Memory management

Files: `kernel/mm/**`, `kernel/include/opaline/{mm,uvm}.h`.

| # | Location | Claim and scenario | Sev. | Conf. |
| --- | --- | --- | --- | --- |
| 3.F1 | `kernel/mm/uvm.c:84-110`; `kernel/fs/efs3.c:951-964` | Truncation never drops cached pages of a shared writable mapping past the new end: after `ftruncate(fd, 0)` and a write further on, `pread` returns old bytes instead of zeros, and `msync`/`munmap` write them back into the hole. | high | medium-high |
| 3.F2 | `kernel/mm/uvm.c:646-661` | `mm_user_access` returns with `mm->lock` released and callers then use user memory directly; a thread sharing the address space can unmap it in between, so the kernel writes into a freed frame owned by another process or faults in kernel mode. | high | medium |
| 3.F3 | `kernel/mm/uvm.c:55-62, 78, 123-135` | The last `memobj_put` clears the file's page cache, then syncs without the lock; a concurrent `mmap` builds a new cache from pre-sync file data. | medium | medium |
| 3.F4 | `kernel/mm/heap.c:110`, `pmm.c:97-115` | Multi-page allocations scan the page bitmap from page 0, bit by bit, under a spinlock with interrupts off: O(pages) per call, about a million bit tests at 4 GiB. | medium | high |
| 3.F5 | `kernel/mm/heap.c:109-116` | `size + header` and alignment wrap near the maximum size, giving an undersized block (today's callers are bounded). | medium | high (code), low (reach) |
| 3.F6 | `kernel/mm/heap.c:102-103, 147` | Double-free detection is cleared on reuse, so a stale pointer freed after the block was reallocated frees a live object (ABA). | medium | high |
| 3.F7 | `kernel/mm/uvm.c:65-82` | The page-cache index array is sized to the highest page touched: mapping a file at a 1 TiB offset allocates about 2 GiB. | medium | medium-high |
| 3.F8 | `kernel/mm/selftest.c` | The kernel self-test does not exercise the user address-space code (fork copy-on-write, area split/merge, `mremap`, `brk`, page-cache coherence, double-free after reuse). `posixtest` covers much of it from user space. | medium | high |
| 3.F9 | `kernel/mm/uvm.c:84-96, 613-617` | `msync` and the last `munmap` write every cached page (no dirty tracking) while holding `mm->lock`. | low-medium | high |
| 3.F10 | `kernel/mm/uvm.c:383-390` | A shared writable mapping without write permission is accepted by `mm_map` itself; only the `mmap` system call refuses it (defence in depth). | low | high |
| 3.F11 | `kernel/fs/vfs.c:497-506` | Writing the file and updating the page cache are two steps; a concurrent `msync` in between writes stale cache over new data. | low | medium |
| 3.F12 | `kernel/mm/uvm.c:663-681` | `mm_write` writes through read-only shared pages without copy-on-write (only the ELF loader uses it). | low | medium |
| 3.F13 | `kernel/mm/vmm.c:222-246` | Freed kernel stack address ranges are never reused. | low | high |
| 3.F14 | `kernel/mm/pmm.c:37, 65-77` | Bootloader-owned memory is handed to the allocator; a problem if boot data still lives there. | low | low |
| 3.F15 | `kernel/proc/syscalls.c:1618-1627` | `mmap` uses the file's vnode without holding a reference; another thread closing the descriptor meanwhile leaves a use-after-free (also 5.4). | low-medium | low-medium |

Sound: page reference counts, TLB invalidation after every change, address-space teardown, copy-on-write,
`fork` failure cleanup, area split/unmap boundaries, `mprotect` permission check before any change,
`mremap`, `brk`, `kcalloc` overflow guard, slab alignment, lock order mm → files → object → file system.

Start with: a write/`ftruncate`/`pread`/`msync` reproducer for 3.F1; whether kernel code is preemptible
and threads share an address space (decides 3.F2, the top security item); 3.F3's window; uvm and
double-free-after-reuse tests.

### Part 4 — Processes and scheduler

Files: `kernel/sched/**`, `kernel/proc/{process,elf,futex,itimer,cred,selftest}.c`, `sched.h`, `proc.h`.
Not read: `wait4`/`clone` dispatch in `syscalls.c`, `cputime.c`.

| # | Location | Claim and scenario | Sev. | Conf. |
| --- | --- | --- | --- | --- |
| 4.1 | `kernel/proc/futex.c:52, 118-119, 141-151`; `kernel/sched/sched.c:104-111` | Lost futex wakeup: a waiter whose timeout or signal already fired stays on the list until it runs; a `FUTEX_WAKE(1)` in that window picks it (newest-first order makes this likely) and a real waiter sleeps forever. Fix direction: skip waiters that are not blocked, or remove them in the wake path. | high | high |
| 4.2 | `kernel/proc/process.c:723-734`; `kernel/proc/signal.c:250-253` | `process_exit` never wakes the stop wait queue; sibling threads stopped by SIGSTOP stay parked, the process never finishes, and the parent's `wait4` blocks. Fix direction: wake `stop_wq` as `process_kill` does. | high | medium |
| 4.3 | `kernel/proc/process.c:625-630` | The vfork parent waits without being killable; if the child blocks before `exec`/`_exit`, nothing ends the parent. | medium | medium |
| 4.4 | `kernel/proc/process.c:502-505` | `execve` waits without being killable for siblings to end; one in a non-interruptible sleep delays it for the whole sleep. | medium | medium |
| 4.5 | `kernel/sched/sched.c:262`; `kernel/proc/futex.c:93` | Timeout multiplications are unchecked: huge timeouts wrap and end early. | low | high |
| 4.6 | `kernel/proc/process.c:90-100` (callers 846, 857, 862) | `process_by_pid` returns a pointer without a reference, used after the lock is released. | low | medium |
| 4.7 | `kernel/proc/process.c:460-463` | The terminal's foreground is moved before thread creation, which can fail, leaving the foreground on a freed process. | low | high |
| 4.8 | `kernel/proc/elf.c:106-109` | Overlap handling assumes program segments in ascending order. | low | medium |
| 4.9 | `kernel/proc/process.c:958-963` | `getpriority`/`setpriority` on a group or user can return EPERM or success depending on process order. | low | medium |
| 4.10 | `kernel/proc/cred.c:36` | Access checks with real IDs also accept the effective group. | low | medium |

Sound: blocking and wakeup primitives (atomic under interrupt-off on one CPU), context switch and time
accounting, thread exit and the dead list, `wait4`'s check-then-sleep, zombie publication before wakeup,
reparenting, reference order in `process_put`, initial stack sizing, vfork completion ordering,
`kill(-1)` batching, interval-timer bookkeeping, ELF header and segment bounds.

Start with: 4.1 (a local fix with a clear negative test: a timed-out waiter, a second waiter, a wake
before the first runs); 4.2; the `test_subprocess` hang is not explained by this part — look at the
`wait4`/`clone` dispatch and whether the child is multi-threaded or stopped.

### Part 5 — System calls and signals

Files: `kernel/proc/syscalls.c`, `signal.c`, `random.c`. Not read: parts of `signal.c`, the
`kill(-1)` permission path, the socket and pipe blocking copies.

| # | Location | Claim and scenario | Sev. | Conf. |
| --- | --- | --- | --- | --- |
| 5.1 | `kernel/proc/random.c:19-30` | `getrandom` returns xorshift128+ output seeded from the TSC (RDRAND mixed in only if present): linear, recoverable from outputs, predictable without RDRAND. CPython uses it for hash seeds and `secrets`. | high | high |
| 5.2 | `syscalls.c` read/write/send/recv (~138-150, ~652-667), `do_recvmsg` (~865-880), `wait4` (~1479-1487), `waitid` (~1496-1520), `select` (~1361-1376) | User pointers checked before a blocking wait and used after it; another thread can unmap them meanwhile (same root cause as 3.F2). | high | medium |
| 5.3 | `syscalls.c` `get_sockaddr` (~524-528) | The length is truncated to 32 bits before the bounds check: `addrlen = 2^32 + 16` passes; only the later pointer check stops it, with the wrong error. | medium | high |
| 5.4 | `syscalls.c` `sys_mmap` (~1614-1626) | The descriptor's file is used without a reference while `mm_map` may sleep (same as 3.F15). | medium | medium |
| 5.5 | `syscalls.c:2050` | **Confirmed.** `renameat2` tests the fourth argument (the new path) instead of the flags, so every `renameat2` call with a valid new path returns EINVAL and flags are never checked. | medium | high |
| 5.6 | `syscalls.c` `setrlimit`, `sys_prlimit` (~1692-1703) | New limits are accepted and ignored (already a recorded known bug). | medium | high |
| 5.8 | `kernel/proc/signal.c` `rt_sigreturn` (~464-500) | RIP and RSP are validated, then read again from the user frame; another thread can change them in between if the kernel can be preempted. Fix direction: copy the frame once. | medium/low | low |
| 5.7 | `syscalls.c` `sys_tgkill` (~1595-1601) | `tgid <= 0` not rejected (Linux: EINVAL). | low | high |
| 5.9 | `syscalls.c` `sched_setaffinity` (~1564-1569) | No EPERM for another user's process; a length under 8 is accepted. | low | high |
| 5.10 | `syscalls.c` timeout conversions (~1267-1274, ~1361-1392, ~1661-1673) | `tv_sec * 1000` wraps for huge values (early wakeup); one wrapped value means "forever". | low | high |
| 5.11 | `syscalls.c` `getrandom` (~1789-1795) | Flags ignored: unknown flags are not EINVAL, `GRND_NONBLOCK` not handled. | low | high |
| 5.12 | `syscalls.c` `get_msg` (~702-720) | An oversized `msg_namelen` is clamped silently (Linux: EINVAL). | low | high |
| 5.13 | `syscalls.c` `sys_rwv` (~164-186) | An iovec length is read again from user memory after a blocking write. | low | medium |
| 5.14 | `syscalls.c` `readlinkat` (~399-415) | The whole caller buffer is checked instead of the result length (EFAULT where Linux succeeds). | low | high |
| 5.15 | `kernel/proc/signal.c` `on_altstack` (~170-172) | Stack range test is `(base, base+size]` instead of Linux's `[base, base+size)`. | low | medium |

Sound: user-pointer bounds in `mm_user_access`; `pread`/`preadv`/`sendfile`/`copy_file_range`
arithmetic; control-message parsing and descriptor release on error; iovecs copied once and clamped;
`sigaction`/`sigprocmask` (SIGKILL/SIGSTOP unblockable, interrupt flag recomputed); `sigreturn` masks;
the temporary `ppoll`/`pselect` mask restore; the restart list; `kill`/`tgkill` permission checks;
root-only `reboot`/`clock_settime`; set-id logic; `sigaltstack`.

Start with: 5.2 together with 3.F2; 5.1 (whether a non-cryptographic generator is acceptable — CPython's
hash seed and `secrets` are concrete consumers); 5.4 and 5.8 depend on kernel preemption in system calls;
5.5 is a one-line fix with a test.

### Part 6 — VFS, pipes, devfs, block layer

Files: `kernel/fs/{vfs,pipe,devfs,block}.c`, `vfs.h`, `block.h`. Not read in depth: `powercut.c`,
`nfc_table.h`.

| # | Location | Claim and scenario | Sev. | Conf. |
| --- | --- | --- | --- | --- |
| 6.1 | `kernel/fs/efs3.c:157, 193-214, 602` | Disk write errors are ignored in the journal commit: a failed in-place write still marks the transaction done, so it is never replayed and the metadata stays torn. The power-cut test cannot catch it (cut writes report success). | high | medium |
| 6.2 | `kernel/fs/devfs.c:48-61`; `vfs.c:192-194, 772-777` | `..` and `getcwd` inside `/dev/shm` fail with ENOENT: the mount's cover vnode rejects `..`. | medium | high |
| 6.3 | `kernel/fs/vfs.c:673`; `devfs.c:141` | Only the rename destination is checked for being a mount point: `rename("/tmp/.shm", "/tmp/x")` succeeds while `/dev/shm` is mounted on it. | medium | high |
| 6.4 | `kernel/fs/vfs.c:513-532` | The file offset is updated without a lock and is shared between duplicated descriptors: two threads appending through one `O_APPEND` descriptor can overwrite each other. | medium | medium |
| 6.5 | `kernel/fs/vfs.c:31-88` | NFC normalisation composes pairs only (no reordering of combining marks): two byte sequences of the same name can stay different files. | medium | medium |
| 6.6 | `kernel/fs/block.c:178-196` | GPT entry size is only checked for `>= 128`; a large entry size reads past a 512-byte buffer; `last_lba < first_lba` underflows the partition size. | low-medium | high |
| 6.7 | `kernel/fs/vfs.c:131-137` | A vnode without a `stat` operation is allowed every access (fail-open, defensive). | low | medium |
| 6.8 | `kernel/fs/vfs.c:202-207` | Entering a mount checks search permission only on the mounted root. | low | medium |
| 6.9 | `kernel/fs/vfs.c:117-129` | `vfs_mount` does not refuse an already-mounted point (boot-time callers only). | low | medium |
| 6.10 | `kernel/fs/vfs.c:435-452` | `O_TRUNC` is ignored with `O_RDONLY` (Linux truncates). | low | high |
| 6.11 | `kernel/fs/pipe.c:40-41` | A large read allocates the whole pipe capacity each time, not the queued length. | low | high |
| 6.12 | `kernel/fs/pipe.c:169-190` | On a partial allocation failure, pipe ends and references are left unbalanced. | low | medium |
| 6.13 | `kernel/fs/vfs.c:623-630, 669-673` | Sticky-bit and permission checks run outside the file-system lock (time-of-check race). | low | medium |

Sound: symlink expansion (buffers, 40-link limit, absolute and relative targets); trailing slashes, `..`
at the root, empty paths, name length; name validation (overlong forms, surrogates); `open` with
`O_EXCL`/`O_NOFOLLOW`/`O_DIRECTORY`; sticky bit; renaming a directory into itself; pipe ring arithmetic,
resizing, `PIPE_BUF` atomicity, EPIPE/SIGPIPE/EAGAIN; FIFO open rules; `getcwd` bounds; vnode reference
counting.

Start with: 6.1 and the journal replay path; the `/dev/shm` mount chain (6.2, 6.3); for the
`test_tarfile` hang this layer looks Linux-correct — the suspect is the symlink mode reported by EFS3's
`stat` or the file type in its directory entries; NFC table coverage; sleeping inside interrupt-off
sections in the pipe and FIFO code.

### Part 7 — EFS3 and `efs3.py`

Files: `kernel/fs/efs3.c`, `tools/efs3.py`.

| # | Location | Claim and scenario | Sev. | Conf. |
| --- | --- | --- | --- | --- |
| 7.1 | `kernel/fs/efs3.c:527-532` (from 822, 852, 1093); `syscalls.c:1017-1023`; `efs3.c:594-607, 959-968` | No size is capped at the largest mappable file (about 4 GiB): `ftruncate(fd, 1<<40)` then `ftruncate(fd, 0)` or `unlink` makes `step_start` index 1 MiB past a 4 KiB block (out-of-bounds kernel read) and feeds garbage to the free path, or loops ~65k transactions holding the lock. Fix direction: EFBIG. | high | medium-high |
| 7.2 | `kernel/fs/efs3.c:1165-1174, 236-252, 883-889` | Rename removes the replaced target before adding the new name; if that fails with ENOSPC, the error is returned but the transaction still commits, so rename fails and the destination is gone. Same pattern in `do_remove` (`:1115`). Fix direction: set the transaction error on any failure after staging. | high | high (path) |
| 7.3 | `kernel/fs/efs3.c:1280-1287` | `symlink`: after an allocation failure the inode and block stay allocated with no reference, and the transaction commits (fsck reports the leak). | medium | high |
| 7.4 | `kernel/fs/efs3.c:414-420, 577-578, 932` | ENOSPC while growing a file leaves a block referenced past the end; `efs3.py`'s fsck then reports a state the kernel itself produced. | medium | high |
| 7.5 | `kernel/fs/efs3.c:597-603` | Truncation zeroes the tail of the last block directly, before its transaction commits: after a power cut the old size remains but its bytes are gone. | medium | medium-high |
| 7.6 | `kernel/fs/efs3.c:366-372` | If the deferred-free list cannot grow (out of memory), the block is freed at once and can be reused in the same transaction. | medium | high |
| 7.7 | `tools/efs3.py:322-334` | `blocks()` returns fewer blocks than the size for sparse files, so the host reader returns short content. | medium | high |
| 7.8 | `tools/efs3.py:346-355, 367-452` | The host fsck accepts directory records the kernel rejects and does not check record coverage, directory size, maximum file size or unique names. | medium | high |
| 7.9 | `kernel/fs/efs3.c:1242-1249` | `readdir` does not check a name's length against its record (out-of-bounds read on a corrupt image). | low | medium |
| 7.10 | `kernel/fs/efs3.c:275-288` | A read error during journal replay skips that block but still marks the transaction done. | low | high |
| 7.11 | `kernel/fs/efs3.c:1181-1183` | The results of updating `..` in a directory rename are ignored. | low | medium |
| 7.12 | `kernel/fs/efs3.c:1446` | Journal position and size from the superblock can wrap or overlap the superblock (corrupt image). | low | medium |

Sound: commit order and checksum coverage (matching `efs3.py`); journal capacity guard; deferred frees
(except 7.6); truncation step accounting; vnode cache reference counting and deferred unlink of open
files; directory record merging and splitting; `fallocate` bounds; matching on-disk layouts between the
kernel and `efs3.py`.

Start with: the systemic "commit after a partial failure" pattern (check every return after a staged
write); size limits on every path that accepts a size; in-place writes inside transactions (7.4, 7.5);
replay error paths; fsck invariants against the kernel's rules. Negative tests named by the reviewer:
truncate a double-indirect file to `1<<40` then to 0; rename over an existing file on a full disk.

### Part 8 — AF_UNIX sockets and hardware drivers

Files: `kernel/net/unix.c`, `net.h`, `kernel/dev/{ahci,pci,keyboard}.c`.

| # | Location | Claim and scenario | Sev. | Conf. |
| --- | --- | --- | --- | --- |
| 8.1 | `kernel/net/unix.c:129-136, 479-485, 569-576` | Descriptors passed in a cycle (`SCM_RIGHTS`) are never freed — there is no garbage collector: send socket A's descriptor over B and B's over A, close both, and both sockets and their queues leak (already listed as a known gap). | high | high |
| 8.2 | `kernel/net/unix.c:441-486`; `syscalls.c:751` | Descriptors in flight are not counted against the send buffer or any limit: 253 descriptors per one-byte message (~170 bytes) let one process pin about 315,000 file references before blocking, per receiver. | high | medium-high |
| 8.3 | `kernel/dev/ahci.c:131-137` | A timed-out command is not aborted (port not stopped, command bit left set): the device may later DMA into a buffer the caller has freed, and the next command rewrites the command table while the old one may be in flight. | high | high (code) |
| 8.4 | `kernel/dev/ahci.c:70-77, 132-139` | Timeouts use the scheduler tick, which is 0 before the timer starts: early-boot waits on a stuck controller never end. | medium | medium |
| 8.5 | `kernel/dev/ahci.c:112-153` | Sector counts above 65,535 are truncated, byte counts overflow at 4 GiB, and a PRD entry holds at most 4 MiB (whether the block layer caps requests below these was not checked). | medium | medium |
| 8.6 | `kernel/dev/keyboard.c:98` | Draining the PS/2 output buffer has no bound: on a machine without an i8042 the status reads 0xFF and boot hangs. | medium-high | high (code) |
| 8.7 | `kernel/dev/pci.c:33-38, 89-91` | Read-modify-write of the whole command/status dword clears write-1-to-clear status bits. | low | high |
| 8.8 | `kernel/dev/pci.c:19-27` | Configuration-space access is not locked (racy only if called after the scheduler starts). | low | medium |
| 8.9 | `kernel/dev/pci.c:50, 68-79` | Devices beyond 64 are dropped silently. | low | high |
| 8.10 | `kernel/dev/ahci.c:125-126, 163-185` | The controller's register area is mapped at a fixed size, and DMA addresses are used without checking 64-bit support. | low-medium | medium |
| 8.11 | `kernel/net/unix.c:1177` | `SO_RCVBUF` is stored but never used. | low | high |
| 8.12 | `kernel/net/unix.c:822` | A 108-byte path without a terminator yields an address length above the maximum. | low | medium |
| 8.13 | `kernel/net/unix.c:431-491` | A zero-length stream send with `SCM_RIGHTS` drops the descriptors (Linux delivers them). | low | medium |
| 8.14 | `kernel/net/unix.c:181-197` | The scatter copy relies on the caller's iovec total matching the message length. | low | medium |

Sound: socket reference counting (backlog, connect/accept hand-off, `socketpair` failure unwinding);
user copies outside interrupt-off sections; partial stream reads, `MSG_PEEK` descriptor references,
`MSG_WAITALL`; sleeps re-check their condition; option clamping and timeouts; AHCI structure layouts and
port start-up; keyboard tables.

Start with: `SCM_RIGHTS` lifetime end to end, with a cycle reproducer; the AHCI timeout path and buffer
lifetime; initialisation order (is the tick running before `ahci_init` and `keyboard_init`?).

### Part 9 — Terminal, shell, user space

Files: `kernel/dev/tty.c`, `programs/sh/sh.c`, `programs/env/env.c`, `user/lib/libc.c`, `rootfs/etc`.
Not read: `crt0.asm`, `sys.h`, `linker.ld`, the small user test programs.

| # | Location | Claim and scenario | Sev. | Conf. |
| --- | --- | --- | --- | --- |
| 9.1 | `programs/sh/sh.c:448-453, 586`; `kernel/main.c:274` | **Confirmed.** A failed `exec` returns 1, which the shell treats as `exit`; the main shell then ends and the kernel powers the machine off: a typo like `exec lss` shuts the computer down. | high | high |
| 9.2 | `kernel/dev/tty.c:597-599` | **Confirmed.** `TCSETS`/`TCSETSW`/`TCSETSF` copy from the user pointer while the console spinlock (interrupts off) is held; an unfaulted page faults with interrupts off and the fault path sleeps on `mm->lock`. Fix direction: copy into a kernel variable first. | high | high (rule), medium (hang) |
| 9.3 | `programs/sh/sh.c:570-579` | Every read error except EINTR is retried without a prompt; a child that leaves `O_NONBLOCK` on the shared terminal makes the shell loop on EAGAIN forever. | medium | medium |
| 9.4 | `programs/sh/sh.c:252` | An empty `PATH` entry searches `/` instead of the current directory. | medium | high |
| 9.5 | `programs/sh/sh.c:354-363` | `mkdir`, `rm`, `rmdir` and `mv` silently ignore extra arguments (`rm a b` removes only `a`). | medium | high |
| 9.6 | `programs/sh/sh.c:405, 434, 458` | Lines with more than 63 words are cut silently, and a redirect after the cut is lost. | low-medium | high |
| 9.7 | `programs/sh/sh.c:470-478` | If saving stdout fails, the redirect is applied but never undone, and the descriptor leaks. | low-medium | high |
| 9.8 | `kernel/dev/tty.c:322-352` | Characters typed without echo do not record their screen width; after echo is turned back on mid-line, Backspace moves the wrong number of cells. | low-medium | medium |
| 9.9 | `kernel/dev/tty.c:291-296, 396-397` | When the 4 KiB input ring is full, bytes (including line ends) are dropped silently. | low-medium | high |
| 9.10 | `programs/sh/sh.c:214` | Only one stopped job is remembered; a second stop orphans the first. | low-medium | high |
| 9.11 | `programs/sh/sh.c:376-399, 423-424` | An unquoted `$VAR` is not split into words (POSIX deviation). | low-medium | high |
| 9.12 | `programs/sh/sh.c:458` | `>` is recognised after quote removal, so `echo '>' f` redirects. | low | high |
| 9.13 | `programs/sh/sh.c:305-371` | `NAME=VALUE` prefixes are dropped for built-in commands. | low | high |
| 9.14 | `kernel/dev/tty.c:358, 388-405` | The canonical line editor hard-codes the erase, end-of-file and Enter keys instead of using the termios settings; `VINTR = 0` would make NUL send SIGINT. | low | high |
| 9.15 | `kernel/dev/tty.c:438` | The foreground group is read after the lock is released, so a Ctrl+C racing `tcsetpgrp` can reach the old group. | low | medium |
| 9.16 | `kernel/dev/tty.c:684-718` | The echo timing self-test can fail under host load (it only runs with `test=tty`). | low | medium |

Sound: job-control order in the shell (`setpgid`/`tcsetpgrp` with SIGTTOU ignored, then reset);
`wait_job`; ring arithmetic; line and history bounds; word-splitting bounds and quoting; `VMIN`/`VTIME`;
`TIOCSCTTY` rules; termios defaults; echo and redraw arithmetic for ASCII; `env`'s exit codes.

Start with: 9.2 and whether `mm_user_access` faults pages in (ties to 2.9); 9.3 with the shared
`O_NONBLOCK` flag; 9.1; echo-state transitions. No test covers termios user copies, a failed `exec` or
input-ring overflow.

### Part 10 — Tests and VM tooling

Files: `tests/posix/posixtest.c`, `tests/python/*`, `tools/vm.py`. Not read in depth: most `posixtest`
groups, the body of `smoke.py`.

| # | Location | Claim and scenario | Sev. | Conf. |
| --- | --- | --- | --- | --- |
| 10.1 | `tests/posix/posixtest.c:~330` | "Floating point after a handler" compares `1.5 * 2 == 3.0`, which the compiler folds at `-O2`: the check cannot fail and does not test FPU state across a signal handler. | medium | high |
| 10.2 | `tools/vm.py:58-59, 99` | The boot test requires `POSIXTEST_OK` only for the static copy, not the dynamic one; only the kernel's own panic on a failed exit stops a broken dynamic run. | medium | medium |
| 10.3 | `tools/vm.py:686-694` | The `cpython` test passes on `Result: SUCCESS` without checking that any test ran; a module whose tests are all skipped passes. | medium | medium |
| 10.4 | `tools/vm.py:374-378` | The line-editing pixel check waits a fixed 0.8 s before the screenshot; under load the screen can still show the old line. | medium | medium |
| 10.6 | `tools/vm.py:463-472` | The persistence test kills the machine as soon as the boot marker prints; a disk write after the marker would race the host fsck. | medium (if real) | low |
| 10.5 | `posixtest.c` `flush_raw` (~1465); `vm.py:424-425` | The keys must be typed within a 3 s window; host delays make the test see them. | low-medium | medium |
| 10.7 | `tools/vm.py:883` | One exception in a session test aborts the whole run and its summary. | low | high |
| 10.8 | `tools/vm.py:478, 538` | The 512 MiB test images are not removed on exceptions. | low | high |
| 10.9 | `tools/vm.py:437` | The shell test ignores the result of its last prompt wait. | low | high |
| 10.10 | `tools/vm.py:206` | `screenshot()` hard-codes a monitor port that can collide with `OPALINE_MONITOR_PORT`. | low | medium |
| 10.11 | `tools/vm.py:281` | Typing `! # % @ ~ ^` or a lone `<` raises KeyError (no test types them yet). | low | high |
| 10.12 | `posixtest.c:~2166` | The label says the interval timer stops at exit, but that is never checked. | low | high |
| 10.13 | `posixtest.c:~2116` | "Fires 5–10 times in 0.4 s" is tight under VirtualBox load. | low | low-medium |
| 10.14 | `tests/python/cpython_tests.txt:97-98` | A Unix-socket sendfile test class is ignored under the "no AF_INET" reason; it may run on AF_UNIX. | low | low |
| 10.15 | `tests/python/cpython_tests.txt:80` | A whole `test_os` sendfile class is ignored under the socket reason, possibly broader than needed. | low | low |

Sound: failure markers matched by the harness; `POSIXTEST_OK` and `PYTHON_SMOKE_OK` printed only with
zero failures; shell-test expectations are not satisfied by the typed command's echo; `#!` chain
expectations; the `cpython` harness's timeouts, per-machine errors and typed-line guard; terminal tests
restore termios; the power-cut test requires at least one real replay; the VirtualBox power-off check.

Start with: the unread `posixtest` groups for the 10.1 pattern (constant operands, globals not reset);
harness paths that could turn a hang into a pass; whether each `cpython_tests.txt` reason fits its
patterns; 10.2.

## Cross-cutting themes

- **User-memory discipline** (parts 2, 3, 5, 9). The "validate, then use later" pattern appears in
  memory management, the system-call layer and the terminal. One audit with one rule fixes all of them.
- **Kernel preemption assumptions** (parts 3, 5). Several findings (3.F2, 5.4, 5.8, 4.6) are real only
  if kernel code can be preempted during a system call. The deeper review should establish this first.
- **Hangs without an escape** (parts 4, 8). Non-killable waits (vfork, `execve` de-threading, stop
  waits) and unbounded hardware polls (AHCI, keyboard) can freeze a process or the boot with no way out.
- **Errors that still commit** (parts 6, 7). Ignored disk-write results and operations that commit
  after a failure undermine the journal's guarantees, which the power-cut test cannot see.
- **Tests that cannot fail or are flaky** (part 10). A few checks prove nothing; some waits are fixed
  sleeps. These matter because every fix in this project relies on a negative gate.

## Not covered by this review

- The two branches in progress (`fix-subprocess`, `fix-tarfile`).
- Parts reviewers said they did not read: CPython build internals (`install_stdlib`,
  `_sysconfigdata`), `cputime.c`, parts of `signal.c`, most `posixtest` groups, `smoke.py`'s body, the
  user test programs, `crt0.asm`.
- Nothing was executed: no reproducers, no negative gates.
