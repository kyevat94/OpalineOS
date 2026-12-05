# OpalineOS — full code review (E0 to E7.5), 2026-11-28

Status: **analysis only, no code changed.** Ten Haiku 5.5 analysts wrote the findings; eight Opus 5.5
reviewers then verified every one of them against the code (section "Opus verification" below, and a
verification table after each part).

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

## Opus verification (2026-11-28)

After the Haiku review, eight Opus 5.5 reviewers (high effort, read-only, fresh context, no contact
between them) re-checked **every finding** against the code at `0db6f9f` (E7 done). Each covered one or
two parts. Each finding got one verdict:

- **Confirmed:** the bug is real as described.
- **Partly:** real, but the scenario, cause or severity is wrong.
- **Not a bug:** the claim is wrong.
- **Fixed since:** the E7.5 page-cache work, commits `8e389ce` and `ff6aa7d`, fixed it.
- **Unverifiable:** reading the code cannot settle it.

Each finding also got a new severity and its location at HEAD. The reviewers also looked for bugs the
Haiku reviewers missed. The orchestrator re-read the code for the three most surprising verdicts (4.1,
5.8, 3.F12) and agrees with all three. Each part's table, marked **Opus verification**, follows the
original Haiku table. **No code was changed.**

### Totals

| Part | Findings | Confirmed | Partly | Not a bug | Fixed since | Unverifiable | Missed (new) |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 1 Boot and build | 12 | 8 | 2 | 2 | 0 | 0 | 1 |
| 2 Architecture, console | 12 | 11 | 1 | 0 | 0 | 0 | 0 |
| 3 Memory | 15 | 7 | 4 | 1 | 3 | 0 | 0 |
| 4 Processes | 10 | 4 | 3 | 3 | 0 | 0 | 2 |
| 5 System calls, signals | 15 | 8 | 5 | 2 | 0 | 0 | 3 |
| 6 VFS (with 6.1) | 13 | 7 | 3 | 3 | 0 | 0 | 1 |
| 7 EFS3 | 12 | 8 | 4 | 0 | 0 | 0 | 2 |
| 8 Sockets, drivers | 14 | 4 | 3 | 7 | 0 | 0 | 2 |
| 9 Terminal, shell | 16 | 11 | 3 | 1 | 0 | 1 | 3 |
| 10 Tests, tooling | 15 | 7 | 2 | 4 | 0 | 2 | 1 |
| **Total** | **134** | **75** | **30** | **23** | **3** | **3** | **15** |

### Was the Haiku report right?

It was useful but unreliable. The locations were mostly accurate, and about **four in five findings
point at something real**: 75 are confirmed and 30 partly right. In most of the partly-right cases the
scenario or the severity is wrong, not the location. The serious errors were these:

- **Both "top security" items were wrong.**
  - The lost futex wakeup (4.1) **is not a bug**: a waiter that consumes a wake returns 0 and re-checks
    the lock word, as on Linux.
  - User memory used after the lock is released (3.F2, 5.2) only **kills the process with SIGSEGV**. It
    does not write into another process's memory, because the kernel reaches the buffer through its
    user address and a kernel fault maps a zero page.
- **The real top items were rated low or missed.**
  - `rt_sigreturn` re-reads RIP from user memory after checking it, so **any process can panic the
    kernel** (5.8, rated medium/low).
  - The same function re-reads `fpstate`, which **leaks kernel memory into the XMM registers**
    (missed).
  - `clone(CLONE_CHILD_SETTID)` writes through `mm_write`, which ignores page protection, so a process
    **can change a file it opened read-only** (3.F12, rated low with the wrong reach).
  - **File descriptors are used without a reference** while a system call sleeps, so another thread's
    `close()` causes a use-after-free (missed; related to 3.F15 and 5.4).
- **Severities were mostly inflated.** Many high and medium findings dropped one or two levels. In Part 8,
  half the findings (7 of 14) are not bugs; three of them claimed a Linux difference that does not
  exist.
- **Three findings were already fixed** by the E7.5 page-cache work (3.F1, 3.F3, 3.F11), which landed
  after the review's base commit.

### Verified priorities

This replaces the "Priorities for the deeper review" list below, which is kept as the Haiku original.

1. **`rt_sigreturn` double fetch** (5.8; 5 Missed 2). An unprivileged kernel panic, plus a leak of
   kernel memory into XMM registers. Fix: copy the frame once and validate the copy.
   **Fixed in E7.6** (2026-11-30, [`e7.6-sigreturn.md`](e7.6-sigreturn.md)).
2. **`mm_write` ignores page protection** (3.F12). `CLONE_CHILD_SETTID` writes into a read-only
   `MAP_SHARED` mapping, so it changes a file opened `O_RDONLY`. Fix: honour the area's protection, or
   use the checked `put_user` path.
   **Fixed in E7.7**, with 3.F10 (2026-11-30, [`e7.7-mm-write.md`](e7.7-mm-write.md)).
3. **Kernel objects used without a reference** (5 Missed 1, 5.4, 3.F15, 4.6). `get_file`,
   `get_sock` and `process_by_pid` return pointers that another thread can free while the call
   sleeps or is preempted. Fix: take a reference in every caller that can sleep.
   **Fixed in E7.8**, with M4.2 (2026-11-30, [`e7.8-references.md`](e7.8-references.md)). 3.F2 and 5.2,
   put in the same sub-stage, were not done and are an open point there.
4. **`ftruncate` beyond EFS3's 4 GiB map limit** (7.1). Any user can trigger an out-of-bounds kernel
   read and thousands of commits under the file-system lock. Fix: return EFBIG.
   **Fixed in E7.9**, with M7.2, 7.9, 7.12 and M7.1 (2026-12-01, [`e7.9-efs3-limits.md`](e7.9-efs3-limits.md)).
5. **Sleeping in a fault while interrupts are off or a spinlock is held** (2.9, 9.2; 5 Missed 3).
   The TCSETS copy under the console lock can hang the whole machine if a sibling thread unmaps the
   page, and `getrandom` writes user memory under a spinlock. Fix: copy into kernel buffers before
   taking the lock, and never sleep in `kernel_user_fault` when IF was clear.
   **Fixed in E7.10** (2026-12-02, [`e7.10-irq-sleep.md`](e7.10-irq-sleep.md)).
6. **`get_sockaddr` copies an untruncated 64-bit length into a stack buffer** (5.3). A latent kernel
   stack overflow, unreachable today only because pre-faulting 4 GiB runs out of memory first. Fix:
   use the 32-bit length.
   **Fixed in E7.12**, with 8.1 and 8.2 (2026-12-04, [`e7.12-sockets.md`](e7.12-sockets.md)).
7. **The EFS3 journal ignores I/O errors** (6.1, 7.10), **and a failed operation still commits**
   (7.2, 7.3, 7.11). Fix: check every write and flush result, and set `tx_error` on every error
   returned after staging.
   **Fixed in E7.11**, with 7.5 and 7.6 (2026-12-03, [`e7.11-journal.md`](e7.11-journal.md)).
8. **A failed `exec` in the shell powers the machine off** (9.1).
9. **`O_APPEND` and file offsets are not atomic** (6.4), including two *separate* opens of the same
   file.
   **Fixed in E7.14**, with 6.2, 6.3, 6.5, 6.10 to 6.13 and M6.1 (2026-12-05, [`e7.14-vfs.md`](e7.14-vfs.md)).
10. **AHCI timeout and error recovery** (8.3 plus the missed TFES recovery). **The unbounded PS/2
    drain** (8.6) hangs on real hardware without an i8042.
11. **Build and tests.**
    - musl completion marker (1.1) and flag tracking (1.4).
    - The FPU check that cannot fail (10.1).
    - The cpython harness accepting modules that ran no tests (10.3).
    - `stop_wq` not woken at exit or de-thread (4.2, 4.4).
    - The SCM_RIGHTS cycle leak (8.1). **Fixed in E7.12** (2026-12-04).

## Haiku summary (original)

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

## Priorities for the deeper review (Haiku original)

Superseded by "Verified priorities" above; kept as written. These are the findings that are most likely to be real and harmful, or that several reviewers reached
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

#### Opus verification — Part 1

| # | Verdict | Sev. | Location at HEAD | Evidence |
| --- | --- | --- | --- | --- |
| 1.1 | Confirmed | medium | `tools/ports/musl.py:62-81` | `fetch_source()` returns when `SRC` exists, and the patch loop runs only after extraction. After an interrupted extraction or a patch failure at line 81, every later build silently ships unpatched source — and the only patch is a regcomp CVE fix (`ports/musl/patches/0001-regex-...CVE-2026-107891.patch`). |
| 1.2 | Partly | low | `boot/efi/main.c:375, 390-392, 405` | Real: `region_insert` drops silently when full after `carve` already shortened `r[i]`, so the carved range disappears, and the first pass (line 405) cuts the map at 512 descriptors without a word. Real firmware maps are far smaller: latent. |
| 1.3 | Not a bug | — | `kernel/mm/vmm.c:155-187, 265-275` | `vmm_init` switches CR3 to the kernel's own tables, whose HHDM covers only RAM-like types plus a WC framebuffer. LAPIC (`apic.c:58`), ACPI (`acpi.c:40`) and the AHCI ABAR (`ahci.c:185`) go through `vmm_map_mmio`, which maps PCD\|PWT (uncached); there is no IOAPIC driver. |
| 1.4 | Confirmed | medium | `tools/ports/musl.py:147, 196-197`; `tools/ports/cpython.py:285` | musl objects depend only on their `.c` mtime: neither headers nor `musl.py` itself (where `CFLAGS` lives) are tracked, unlike zlib and libffi, which include `__file__`. CPython adds only `pyconfig.h`, so edits to `CFLAGS`/`MODULE_FLAGS` in `cpython.py` or to `Include/*.h` leave stale objects. |
| 1.5 | Confirmed | low | `tools/build.py:341-345` | `.asm` objects depend only on the source (and `build.py`). Latent: no `.asm` in the tree uses `%include`. |
| 1.6 | Confirmed | low | `tools/build.py:135-137` | `replace(os.sep,"_").replace(".","_")` sends `a/b.c`, `a_b.c` and `a.b.c` to the same object. Running the mapping over `kernel/`, `user/`, `boot/` and `tests/` finds no collision today. |
| 1.7 | Confirmed | low | `tools/mkimage.py:108` | `self.now = datetime.datetime.now()` stamps every directory entry. The GUIDs are deliberately reproducible (`uuid5`, lines 40-43), so the timestamps are the only thing breaking byte-reproducibility. |
| 1.8 | Not a bug | — | `tools/build.py:189-192` | musl ships `stdarg.h` (`build/sysroot/include/stdarg.h`), so the stated scenario works. Only clang-only headers (`stdatomic.h`, intrinsics) are missing, and those fail loudly at compile time. |
| 1.9 | Confirmed | low | `tools/ports/sqlite.py:63-64` | An existing `sqlite3.c` short-circuits fetching, with no marker. A truncated amalgamation almost always fails to compile, so the failure is loud, not silent. |
| 1.10 | Partly | low | `boot/efi/main.c:209-225` | Segment data *is* bounds-checked (`offset + filesz > size` fails, line 224). Missing: a check of the program-header table itself (`phoff + i*phentsize`, lines 210/222) and of `filesz <= memsz`, without which the memcpy can overrun the kernel's pages. |
| 1.11 | Confirmed | low | `boot/efi/main.c:331-342, 547-552` | Every boot PTE is `PRESENT\|WRITE` with no NX until `vmm_init` loads the kernel's W^X tables. A design choice with a short window. |
| 1.12 | Confirmed | low | `tools/ports/zlib.py:99-101`; `tools/ports/libffi.py:142-145` | zlib tracks the `.c`, `zconf.h` and the script; libffi the `.c`, the generated `ffi.h`/`fficonfig.h` and the script. Internal headers (`zutil.h`, `deflate.h`, `ffi_common.h`) are not tracked: latent with pinned sources. |

**Missed:** `boot/efi/main.c:562-565` → `116-128` (low): if the retried `ExitBootServices` also fails, `fail()` still sees `console_alive == 1` and calls `ConOut`, `ConIn->ReadKeyStroke`, `BS->Stall` and `ResetSystem`; after a failed `ExitBootServices` the UEFI spec allows only `GetMemoryMap`/`ExitBootServices`, so on firmware that shut down partially the error path can hang or fault instead of showing the message.

**"Sound" claims:** those checked hold: SHA-256 verified before extraction in all four ports, `filter="data"`, zip member names checked, `ExitBootServices` retried once with a fresh map (except the error path under Missed). The EFI structure layouts and the `pyconfig.h` values were not re-verified.

**Verdict:** of 12 findings, 8 are confirmed, 2 partly right (1.2 is latent; 1.10's main claim is wrong, segment bounds are checked) and 2 not bugs (1.3: the kernel maps MMIO uncached under its own tables; 1.8: musl has `stdarg.h`). Severities were mostly fair; 1.1 was overstated as high and 1.2 as medium. Fix first: a completion marker for musl written after patching (1.1); `__file__` and header tracking in `musl.py`'s staleness check (1.4).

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

#### Opus verification — Part 2

| # | Verdict | Sev. | Location at HEAD | Evidence |
| --- | --- | --- | --- | --- |
| 2.1 | Confirmed | low | `kernel/console.c:486-490` (OSC state `:427-430`) | `utf8_byte` passes only bytes below 0x80 to `escape_byte`; any lead byte sets `con.esc = ESC_NONE`, so the rest of a non-ASCII OSC title is drawn on screen. It shows only when a program sets a non-ASCII title; the CPython REPL sends no OSC. |
| 2.2 | Confirmed | low | `kernel/console.c:466-481` | `draw_codepoint` always advances one column (`con.col++`), with no width table. Wide CJK and emoji and combining marks break column agreement with pyrepl; precomposed Latin text (Portuguese) is not affected. |
| 2.9 | Partly | medium | `kernel/arch/x86_64/idt.c:71-87`; trigger `kernel/dev/tty.c:597-599` | Reachable: TCSETS `memcpy`s from the user `arg` under the console spinlock, and if another thread unmapped that page, the fault runs `mm_fault` and `mutex_lock(&mm->lock)`, which can sleep with the spinlock held; the next `console_lock` caller then spins with interrupts off and the whole system hangs. The `cli` at line 89 is not the problem (`iretq` restores RFLAGS); the bug is sleeping when the faulting context had IF clear or held a spinlock. |
| 2.3 | Confirmed | low | `kernel/dev/rtc.c:98` | `ns > now ? ns - now : 0` clamps, so a time earlier than the uptime (seconds after 1970) reads back as the uptime. Cosmetic: an unsigned epoch cannot store the value anyway. |
| 2.4 | Confirmed | low | `kernel/arch/x86_64/idt.c:51-52, 97-113, 120` | A user-mode NMI or #MC goes to `process_fault` (SIGSEGV), a kernel-mode one to `panic_exception`. Worse than stated: the following `user_return` runs on the IST stack and may sleep there; external NMIs are masked anyway by 2.6. |
| 2.5 | Confirmed | low | `kernel/arch/x86_64/idt.c:28, 35-45` | Every gate is `0x8E` (DPL 0), so a user `int3` (or `int 0x80`) raises #GP, which `process_fault` turns into SIGSEGV instead of SIGTRAP. |
| 2.6 | Confirmed | low | `kernel/dev/rtc.c:23` | `outb(0x70, reg \| 0x80)`, and nothing in the kernel writes port 0x70 with bit 7 clear, so chipset NMIs stay masked after `time_init`. |
| 2.7 | Confirmed | low | `kernel/dev/acpi.c:56-68` | Neither `map()` result is checked for NULL, there is no checksum, and a `root->length` below 36 underflows `count`, so the loop reads unmapped memory and panics at boot. Firmware is trusted: low. |
| 2.8 | Confirmed | low | `kernel/dev/acpi.c:87, 92-97, 114-115, 122` | `dsdt->length - sizeof *dsdt` is unchecked and the `_S5_` parse can read about 15 bytes past `len`. FADT offsets 40, 64 and 68 are read without checking `fadt_len`. |
| 2.10 | Confirmed | low | `kernel/sched/sched.c:143-144, 359` (no CR4 write besides `kernel/mm/vmm.c:150`) | Nothing sets CR4.OSFXSR/OSXMMEXCPT or clears CR0.EM, so `fxsave` and `ldmxcsr` rely on the x64 UEFI hand-off having enabled SSE. Latent; works on today's firmware. |
| 2.11 | Confirmed | low | `kernel/console.c:176-187` | `cell_w` and `cell_h` are not checked for zero before the division at lines 186-187, and `codepoints_offset + count*4` is never bounds-checked. The font file is built in: low. |
| 2.12 | Confirmed | low | `kernel/arch/x86_64/apic.c:83-84` | The loop polls up to 1e8 `inb` before panicking, roughly 100 s at about 1 µs per port read. Only on a machine whose PIT channel 2 does not count. |

**Missed:** none beyond the scope already covered.

**"Sound" claims:** they hold for what was re-read (SYSCALL entry runs `syscall_dispatch` after `sti` and does `cli` before SYSRET or IRETQ; CSI parameter bounds, deferred wrap, RTC reading). One qualification on "UTF-8 decoding": overlong forms are accepted, so `C0 9B` decodes to U+001B and starts an escape sequence (`kernel/console.c:501`, `:461`) instead of becoming U+FFFD. GDT, TSS, IST and the `sigreturn` checks were not re-checked here (see 5.8 for `sigreturn`).

**Verdict:** all 12 findings are real (11 confirmed, 1 partly right) and none is wrong, but almost all are low-impact robustness issues against trusted firmware or input. The one that matters, 2.9, was rated "low confidence" though it is reachable from user space and can hang the system together with the TCSETS copy (9.2). Fix first: make `kernel_user_fault` refuse to sleep when the faulting context had IF clear (kill or return EFAULT instead), and copy the termios struct before taking `console_lock` (`tty.c:597-599`); then the ACPI length checks (2.7, 2.8).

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

#### Opus verification — Part 3

| # | Verdict | Sev. | Location at HEAD | Evidence |
| --- | --- | --- | --- | --- |
| 3.F1 | Fixed since | — | `kernel/mm/uvm.c:142-155`, `kernel/fs/vfs.c:541-550` | Since `8e389ce` (race fallback in `ff6aa7d`), `ftruncate`, `truncate` and `O_TRUNC` go through `vnode_truncate`, which cuts the file and zeroes cached pages past `size` in one step under `obj->lock` (`zero_past`), so `pread` and `msync` see zeros. Left over, cosmetic: a later sync writes those zeroed pages into the hole as real zeros, so the file stops being sparse. |
| 3.F2 | Partly | low | `kernel/mm/uvm.c:722-737`, `kernel/arch/x86_64/idt.c:68-94` | The window is real: system calls run with interrupts on (`syscall.asm:71`), the timer preempts kernel-mode ticks too (`sched.c:160`), and CLONE_VM threads share the mm. But the kernel reaches the buffer through its user address, so it never writes into a freed frame: the access faults, `kernel_user_fault` maps a kernel-only zero page and force-kills the process with SIGSEGV, where Linux would return EFAULT. |
| 3.F3 | Fixed since | — | `kernel/mm/uvm.c:104-113, 213-219` | Since `8e389ce`, the last shared area syncs in `memobj_unshare` under `obj->lock` while `file->memobj` still links the cache, and clears `writable`; a concurrent `mmap` finds the same cache and waits on the lock. The sync in `memobj_put` (`uvm.c:163`) is now a no-op. |
| 3.F4 | Confirmed | medium | `kernel/mm/pmm.c:97-115`, `kernel/mm/heap.c:109-110` | `alloc_run` tests bit by bit from page 0 under an interrupts-off spinlock. HEAD makes it hotter: every path system call now does `kmalloc(PATH_MAX)` (`syscalls.c:112`), 4096+64 bytes, a 2-page allocation through `alloc_run`. |
| 3.F5 | Partly | low | `kernel/mm/heap.c:109` | The wrap exists (`size + HEADER_SIZE` unguarded), but nothing reaches it: user-controlled sizes are bounded (`controllen <= OPTMEM_MAX` at `syscalls.c:798`, file sizes below 2^63, `memobj_page` arrays at most 2^55 bytes). Low, not medium. |
| 3.F6 | Partly | low | `kernel/mm/heap.c:103, 147` | True that `obj[1]` is cleared on allocation, so a stale pointer freed after reuse is not detected. That is a limit of a best-effort debug check shared by any free-list allocator without quarantine, not a heap defect; the bug would be in the caller. |
| 3.F7 | Confirmed | medium | `kernel/mm/uvm.c:66-74, 282-288` | `memobj_page` grows `pages[]` to `index+1` with no check against the file size, so a 1 TiB offset asks for a 2 GiB contiguous run (through `alloc_run`, interrupts off). At HEAD MAP_PRIVATE file faults also go through it, so any readable file reaches it; only a failed `krealloc` falls back to a private page. |
| 3.F8 | Confirmed | low | `kernel/mm/selftest.c` | The self-test covers only pmm, vmm and heap. `posixtest` now covers much more from user space (page cache, truncate, mremap at `tests/posix/posixtest.c:303-450`), so this is a test gap only. |
| 3.F9 | Confirmed | low | `kernel/mm/uvm.c:86-96, 106-113, 686-695` | `msync` and the last shared unmap write every cached page below EOF, with no dirty tracking, while holding `mm->lock`. At HEAD the cache also holds pages faulted in by private mappings, so the write-back can be larger. |
| 3.F10 | Confirmed | low | `kernel/mm/uvm.c:446-457` | `mm_map` sets `may_write=false` but still accepts PROT_WRITE on a shared file mapping; only `sys_mmap` (`syscalls.c:1631`) refuses it. Every kernel caller maps anonymous memory, so this is defence in depth only. |
| 3.F11 | Fixed since | — | `kernel/mm/uvm.c:129-140`, `kernel/fs/vfs.c:500-539` | Since `8e389ce`, `memobj_write` does the file write and the cache update under `obj->lock`, and `memobj_sync` takes the same lock. A write that raced the cache's creation is repeated under the lock (`ff6aa7d`). |
| 3.F12 | Partly | **high** | `kernel/mm/uvm.c:739-757, 257`; `kernel/proc/process.c:608-611` | The reach is wrong: besides the ELF loader, `clone(CLONE_CHILD_SETTID)` calls `mm_write` on a user-chosen `child_tid`. `mm_write` never checks `allowed()`, and for a shared area `ensure_page` returns the object page itself, so a read-only `MAP_SHARED` mapping of an `O_RDONLY` file lets the kernel write the TID into that file's page cache; every MAP_PRIVATE mapping of the file sees it, and the next writable sync puts it on disk. |
| 3.F13 | Confirmed | low | `kernel/mm/vmm.c:219-246` | `stack_region_next` only grows, and `vmm_free_stack` unmaps pages without giving the range back. The page-table pages under that range are never freed either. |
| 3.F14 | Not a bug | — | `kernel/mm/pmm.c:37`, `boot/efi/main.c:145-158` | The bootloader tags everything the kernel keeps (`boot_info`, memory map, page tables, font) as `BOOT_MEM_BOOT_DATA` or `BOOT_MEM_KERNEL`; only temporary buffers stay `BOOT_MEM_BOOTLOADER`. The kernel runs on its own stack (`entry.asm:22`), and `pmm_init` allocates nothing while reading the region list. |
| 3.F15 | Confirmed | medium | `kernel/proc/syscalls.c:117-119, 1626-1635`; `kernel/mm/uvm.c:448, 460` | `get_file` returns `fds[fd]` with no reference, and `sys_close` (`syscalls.c:339-345`) frees the file and puts the vnode at once, so a preempted `sys_mmap` can call `vnode_ref` or `file_memobj` on a freed vnode. The mmap window is short, but every fd system call has the same pattern, and the blocking ones have wide windows (5.4). |

**Missed:** none beyond the corrected reach of 3.F12, which is the most serious item in this part.

**"Sound" claims:** they hold for what was checked: TLB invalidation (`invlpg` when the table is live, single CPU); copy-on-write, including the new read-only cache pages and the `mprotect` "still COW" check; the `kcalloc` overflow guard; lock order mm → files → memobj → fs (`file_memobj` runs before `mm->lock`; `memobj_unshare` and `memobj_put` run under it).

**Verdict:** of 15 findings, 3 are fixed since `8e389ce`/`ff6aa7d` (3.F1, 3.F3, 3.F11), 1 is not a bug (3.F14), 4 are partly right (3.F2, 3.F5, 3.F6, 3.F12) and 7 confirmed. Severities were mostly inflated: 3.F2, the report's "top security item", ends in a SIGSEGV, not a write into another process's frame. The real top item, 3.F12, was rated low because the reviewer missed the user-reachable caller. Fix first: 3.F12 (`mm_write` must honour the area's protection, or CLONE_CHILD_SETTID must use the checked `put_user` path); 3.F15 (descriptor references across system calls); 3.F7 with 3.F4 (bound the page-cache index by the file size, stop scanning from page 0).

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

#### Opus verification — Part 4

| # | Verdict | Sev. | Location at HEAD | Evidence |
| --- | --- | --- | --- | --- |
| 4.1 | Not a bug | — | `kernel/proc/futex.c:118-123`, `kernel/sched/sched.c:104-111` | A `FUTEX_WAKE` that reaches a waiter already timed out or interrupted (but not yet run) sets `w.woken`, and `futex_wait` then returns 0 (`return w.woken ? 0 : r;`). The wake goes to a thread that reports a real wakeup and re-checks the lock word, exactly as Linux does (`if (!futex_unqueue(q)) return 0;`), so musl's mutexes and condition variables lose no wakeup. *(Re-checked by the orchestrator.)* |
| 4.2 | Partly | low | `kernel/proc/process.c:723-734`; `kernel/proc/signal.c:252` | True that `process_exit` never wakes `stop_wq`, where a stopped thread waits non-interruptibly. But it needs SIGSTOP to land while another thread is already in `sys_exit_group` before `process_exit` takes `list_lock` (`stop_process` refuses once `exiting` is set), and SIGCONT or SIGKILL still ends it (`process_kill` wakes `stop_wq`, line 644): a narrow, recoverable race, not high. |
| 4.3 | Confirmed | low | `kernel/proc/process.c:625-628` | `waitqueue_wait(&vfork_wq)` sleeps with `interruptible=false`, so even SIGKILL to the vfork parent does nothing until the child execs or ends. Killing the child frees the parent (`process_finish` sets `vfork_done`), hence low. |
| 4.4 | Partly | low | `kernel/proc/process.c:502-503` | A delay from a sibling in a short non-interruptible sleep also happens on Linux, so that part is not a bug. The real hang is a stopped sibling: SIGSTOP during `exec_image` parks it on `stop_wq`, `thread_interrupt` (line 499) cannot wake it, and `execve` waits on `dethread_wq` until SIGCONT or SIGKILL (the root cause of 4.2). |
| 4.5 | Confirmed | low | `kernel/proc/futex.c:93`; `kernel/sched/sched.c:262` | `(u64)sec * 1000`, `timeout_ms * TIMER_HZ` and `ticks + …` are unchecked, so timeouts above about 1.8e13 s wrap and end early. musl and CPython never pass values that large. |
| 4.6 | Confirmed | low | `kernel/proc/process.c:90-100` (callers 846, 857, 862; also `syscalls.c:1597-1600`, `cputime.c:116`) | `process_by_pid` returns a pointer without a reference, and since system calls are preemptible the target can be reaped and freed before use. The worst caller is `sys_kill`, whose `signal_send_process(p)` could write into freed memory; the window is a single preemption point. |
| 4.7 | Partly | low | `kernel/proc/process.c:460-467` | `tty_set_foreground(sid, pgid)` stores ids, not a pointer (`tty.c:85`), so nothing points at a freed process. What is real: if `new_user_thread` fails with ENOMEM, the terminal's foreground is left on a process group that does not exist. |
| 4.8 | Not a bug | — | `kernel/proc/elf.c:106-115` | The ELF gABI requires PT_LOAD entries in ascending `p_vaddr` order. A file that breaks it fails to load (the `mm_write` into an unmapped range takes the `nomem` path); nothing is silently corrupted. |
| 4.9 | Not a bug | — | `kernel/proc/process.c:958-963` | Any EPERM or EACCES makes the result an error whatever the order (`r` returns to 0 only from `-ESRCH`). Only which of the two errors is reported depends on order, which copies Linux's `set_one_prio` line for line. |
| 4.10 | Confirmed | low | `kernel/proc/cred.c:36` (via `cred_in_group`, `:22`) | With `real=true` the check still calls `cred_in_group`, which accepts `c->egid`, so `access()` in a setgid program grants rights through the effective group. Linux's `access()` checks only the real gid and supplementary groups. |

**Missed:**
- `kernel/proc/futex.c:94-96` with `:169` (low): `FUTEX_CLOCK_REALTIME` is masked off and an absolute `FUTEX_WAIT_BITSET` deadline is compared with `time_ms()` (time since boot), while CLOCK_REALTIME is `boot_epoch_ns + uptime` (`rtc.c:88-93`); a wall-clock deadline (about 1.8e9 s) sleeps for decades. musl 1.2.6 uses relative `FUTEX_WAIT`, so current user space does not hit it.
- `kernel/proc/process.c:612-618` (and `:457-467`) (low): after `list_add(c)`, a failed `new_user_thread` does `list_remove` then `kfree`, ignoring `refs`; a concurrent `kill(-1)` or `killpg` that already batched `c` (`refs++`, line 902) then calls `signal_send_process` and `process_put` on freed memory. Needs ENOMEM at that exact moment.

**"Sound" claims:** they hold for what was re-read (block/wakeup primitives under interrupts off, context switch and time accounting, the dead list, `wait4`'s check-then-sleep, zombie publication before wakeup, `process_put` order, vfork completion, `kill(-1)` batching, ELF bounds). One qualification: waiting on `stop_wq` cannot be interrupted, the root of 4.2 and 4.4. Interval-timer bookkeeping was not re-checked.

**Verdict:** of 10 findings, 4 are real as described, 3 partly right and 3 not bugs. Both "high" findings were badly inflated: 4.1, the headline lost wakeup, is wrong (the code matches Linux), and 4.2 is a narrow race that SIGCONT or SIGKILL recovers. Fix first: wake `stop_wq` in `process_exit` and in `execve`'s de-thread loop (4.2, 4.4); take a reference in `process_by_pid` and its callers (4.6).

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

#### Opus verification — Part 5

| # | Verdict | Sev. | Location at HEAD | Evidence |
| --- | --- | --- | --- | --- |
| 5.1 | Partly | medium | `kernel/proc/random.c:32-60` | xorshift128+ seeded and re-stirred from the TSC, and the file's own comment says it is not for cryptography. But with RDRAND every 8-byte word is XORed with a fresh RDRAND value (line 54), so output is predictable only without RDRAND or when 10 tries fail; whether the VirtualBox guest exposes RDRAND is settled by CPUID.1:ECX[30] in the VM. |
| 5.2 | Partly | low | `syscalls.c:145-157, 665-673, 872-893, 1487-1497, 1519-1541, 1324-1351`; `arch/x86_64/idt.c:68-94` | The race is real (system calls run with IF=1, the timer calls `schedule()` from any context, waits sleep), but it is not corruption: CR0.WP is set and a kernel fault on a user address either demand-faults it or maps a kernel-only zero page and kills the process with SIGSEGV, where Linux returns EFAULT. It panics only if the kernel holds `mm->lock` itself or `pmm_alloc_page` fails. |
| 5.3 | Partly | medium (latent critical) | `syscalls.c:530-536` | The `(u32)len` truncation matches Linux (`int addrlen`); the real defect is that `user_ok(addr, len)` and `memcpy(out->data, addr, len)` use the untruncated 64-bit `len` on a 133-byte on-stack `struct sock_addr` (reachable from `bind`/`connect`/`sendto`). For `0x1_0000_000A`, `mm_user_access` pre-faults every page (one `pmm_alloc_page` each), which exhausts the 512 MiB VM and returns EFAULT, so a lazy mapping cannot reach the overflow; the only theoretical route (about 1M adjacent MAP_SHARED mappings of one shm page) is untested. Fix: use `(u32)len` for both. |
| 5.4 | Confirmed | medium | `syscalls.c:1622-1635`; `uvm.c:448, 460` | `file = f->vn` is taken without `vnode_ref`, and `mm_map` takes its reference only later (after `kcalloc` and, for shared mappings, inside `file_memobj`). A preemption or sleep in that window lets another CLONE_VM thread `close()` the descriptor and drop the last reference: use-after-free. |
| 5.5 | Confirmed | low | `syscalls.c:2058` | `r = d && nr == SYS_renameat2 ? -EINVAL : ...` tests `d` (the new-path pointer), not the flags (`e`), so every `renameat2` with a non-NULL new path returns EINVAL. Low: `rename` and `renameat` have their own cases (2056-2057), so only direct `renameat2` callers break. |
| 5.6 | Confirmed | low | `syscalls.c:2148, 1700-1701` | `SYS_setrlimit` is `r = 0` and `sys_prlimit` does `(void)new_limit`: limits are accepted, never applied or validated (no EINVAL for soft > hard). Already a recorded known bug. |
| 5.7 | Confirmed | low | `syscalls.c:1603-1606` | `tgid > 0 && ...` lets `tgkill(tgid <= 0, ...)` behave as `tkill`, where Linux returns EINVAL. A fix needs its own path, since `tkill` passes `tgid = 0` on purpose (line 2168). |
| 5.8 | Confirmed | **high** | `kernel/proc/signal.c:473, 491` | `mc->rip` and `mc->rsp` are checked against `USER_TOP`, then re-read from user memory at 491; the `user_ok`, `memcpy` and `fxrstor` in between force the reload, and `user_ok` can sleep on `mm->lock`. A sibling thread can swap in a non-canonical RIP, and IRETQ then raises #GP in ring 0, which goes to `panic_exception` (`idt.c:120`): any unprivileged process can panic the kernel. |
| 5.9 | Partly | low | `syscalls.c:1572-1577` | The missing EPERM for another user's thread is real, but the call does nothing anyway. A length under 8 is not a bug: Linux's `get_user_cpu_mask` also accepts `len < cpumask_size()`. |
| 5.10 | Confirmed | low | `syscalls.c:1280, 1375, 1675, 1243` | `(u64)tv_sec * 1000` wraps for huge `tv_sec`, and `poll_wait` then adds it to `time_ms()`, which can wrap again. A "practically infinite" timeout (`tv_sec = INT64_MAX`) can return at once or early, where Linux sleeps for ever. |
| 5.11 | Partly | low | `syscalls.c:1797-1802, 2156` | The flags are never passed (`sys_getrandom(a, b)`), so unknown flags are not EINVAL. Ignoring `GRND_NONBLOCK` is correct: this generator never blocks. |
| 5.12 | Not a bug | — | `syscalls.c:720-722` | Linux's `__copy_msghdr` also clamps `msg_namelen` to `sizeof(struct sockaddr_storage)` silently. The only difference is ordering: a negative `namelen` with `name == NULL` is EINVAL here, while Linux zeroes it first. |
| 5.13 | Confirmed | low | `syscalls.c:177-181` (also `sys_prwv` 216-220) | `sys_rwv` reads `iov[i]` straight from user memory and re-reads `iov[i].len` after a blocking `sys_read`/`sys_write`. Benign: either the short-read `break` decision changes, or an unmapped array kills the process (5.2's path). |
| 5.14 | Confirmed | low | `syscalls.c:413` | `user_ok(buf, size, true)` checks and pre-faults the whole caller buffer before `vfs_readlink`. A buffer whose unused tail is unmapped gets EFAULT, where Linux copies only the result length and succeeds. |
| 5.15 | Not a bug | — | `kernel/proc/signal.c:173-175` | Linux's `__on_sig_stack` for downward-growing stacks (x86) is exactly `sp > sas_ss_sp && sp - sas_ss_sp <= sas_ss_size`, the same `(base, base+size]` range. |

**Missed:**
1. `syscalls.c:117-119` with `145-157` (high; overlaps 3.F15): `get_file` returns the `struct file` without `file_ref`. While `file_read` sleeps in `vnode_read_at` (`vfs.c:558`), e.g. on a pipe, another thread's `close()` can `file_put` and free `f` (`vfs.c:383-388`); line 560 then reads `f->vn` and `f->offset` from freed memory. The same holds for `get_sock` users and `poll_wait`'s `file_poll`.
2. `kernel/proc/signal.c:478, 483` (high): the `mc->fpstate` pointer passes `user_ok` and is re-read for the `memcpy`; a racing thread can point it at the kernel direct map, and `fxrstor` then loads 512 bytes of kernel memory into the caller's XMM registers (information leak). An unmapped kernel address panics instead.
3. `random.c:41-60` with `syscalls.c:1798-1800` (medium): `random_bytes` writes up to 32 MiB of user memory under a spinlock with interrupts off (a long interrupts-off stall). If a sibling unmaps the buffer meanwhile, the fault runs `mm_fault`'s `mutex_lock` with IF=0 while the random lock is held.

**"Sound" claims:** most hold (the `mm_user_access` bounds, `sigaction`/`sigprocmask`, the `ppoll`/`pselect` masks). Three need correcting: "iovecs copied once and clamped" is true only for `get_msg` — readv, writev, preadv and pwritev read the array straight from user memory (5.13); `sigreturn` is not sound (5.8 and Missed 2); and `mm_user_access` pre-faults every page of a range, so its cost grows with `len`.

**Verdict:** of 15 findings, 8 are confirmed, 5 partly right and 2 not bugs (5.12, 5.15); the location hints were accurate. Severities were off both ways: 5.2 was inflated (a forced SIGSEGV, not corruption) and 5.8 badly deflated (an unprivileged kernel panic). The reviewer missed the descriptor-without-reference use-after-free and the `fpstate` double fetch. Fix first: take a `file_ref` in `get_file` callers that can sleep (also fixes 5.4); copy the `rt_sigreturn` frame once and validate the copy (5.8, Missed 2); make `get_sockaddr` use the truncated length (5.3).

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

#### Opus verification — Part 6

6.1 is verified with Part 7 (it is about the journal commit in `efs3.c`).

| # | Verdict | Sev. | Location at HEAD | Evidence |
| --- | --- | --- | --- | --- |
| 6.2 | Confirmed | low | `kernel/fs/devfs.c:48-55`; `vfs.c:192, 816-824` | `..` from the mounted root `/tmp/.shm` moves to `covers` (devfs `shm_vnode`), whose `empty_lookup` answers only `.`, so it returns ENOENT; `vfs_path_of` takes the same route, so `getcwd` fails in `/dev/shm` (and in `/tmp/.shm`). It contradicts the comment at devfs.c:140, but it is rare in practice (`shm_open` uses absolute names): low, not medium. |
| 6.3 | Partly | low | `kernel/fs/vfs.c:717` (`not_busy` checks only `nd`/`nn`) | True that only the destination is checked, but the cited scenario matches Linux: the source of a bind mount may be renamed, and the mount follows the vnode, so `/dev/shm` keeps working. The real deviation is a source that is itself a mount point: root's `rename("/dev", "/devx")` succeeds where Linux returns EBUSY. |
| 6.4 | Confirmed | medium | `kernel/fs/vfs.c:567-576` (also `560`) | `O_APPEND` does `stat` then `vnode_write_at` with no lock across both, and `f->offset += r` is an unlocked read-modify-write, while system calls are preemptible. Wider than reported: two processes with *separate* `O_APPEND` opens can also overwrite each other (Linux sets the append position under the inode lock and uses `f_pos_lock` for a shared file). |
| 6.5 | Confirmed | low | `kernel/fs/vfs.c:86-89` | The code composes a code point only with the one just before it. The table covers two-mark cases like (U+00E2, U+0323), but `a`+U+0301+U+0323 becomes U+00E1 U+0323 while `a`+U+0323+U+0301 becomes U+1EA1 U+0301, and Hangul L+V and singletons (U+212B) are not handled; Linux does no normalisation at all, so only exotic names are affected. |
| 6.6 | Partly | low | `kernel/fs/block.c:183-196` | The overrun comes from an `entry_size` that is not a multiple of 128 (`offset % 512` > 384), not a "large" one; when it happens the read runs past the static `sector[512]` without a crash. The `last_lba < first_lba` underflow is real, but `raw_io` still checks against the whole disk (`block.c:59`), and the GPT comes from our own boot image. |
| 6.7 | Not a bug | — | `kernel/fs/vfs.c:132` | Every `vnode_ops` in the tree defines `.stat` (devfs.c:34/35/61/92, pipe.c:164/254, tty.c:659, unix.c:743, efs3.c:1424), so the fail-open branch is unreachable. `vfs_stat`/`vfs_lstat` (vfs.c:728/737) already call `stat` without a NULL check. |
| 6.8 | Not a bug | — | `kernel/fs/vfs.c:202-207` | This is Linux behaviour: the walk crosses onto the mounted root and checks search permission on that inode; the covered directory's mode does not count. The parent's x bit is still checked before the lookup (vfs.c:177-179). |
| 6.9 | Not a bug | — | `kernel/fs/vfs.c:117-129` | There are only two callers, both at boot and run once (`main.c:77` `/dev`, `devfs.c:160` `/dev/shm`), and no mount system call exists. A second mount on the same path would stack on the mounted root, as overmounting does on Linux. |
| 6.10 | Confirmed | low | `kernel/fs/vfs.c:452` | `O_TRUNC` requires MAY_WRITE (line 436), but the truncate is skipped when `acc == O_RDONLY`. Linux's `do_open` truncates a regular file whatever the access mode. |
| 6.11 | Confirmed | low | `kernel/fs/pipe.c:40-41` | `bsize = MIN(n, cap)` is allocated before the wait, whatever `len` is. Bounded by the default 4 KiB capacity; after `F_SETPIPE_SZ` 1 MiB every large read allocates 1 MiB, and under memory pressure `read()` can fail with ENOMEM where Linux would not. |
| 6.12 | Partly | low | `kernel/fs/pipe.c:187-189` | If only one `file_new` fails, the other end is returned to nobody: `sys_pipe2` (`syscalls.c:498-499`) returns the error without putting it, so the file, vnode and buffer leak. References stay consistent, so this is an out-of-memory leak, not corruption. |
| 6.13 | Confirmed | low | `kernel/fs/vfs.c:667-682, 715-718` | `may`, `sticky_ok` and the busy check run as separate lookups before `ops->remove`/`rename`, and the efs3 mutex is taken per operation, so the thread can be preempted in between. Exploiting it needs root or the directory's owner to swap the name meanwhile: low. |

**Missed:**
- `kernel/fs/pipe.c:329-330` (low): if `file_new` fails in `fifo_open`, the open is abandoned but `p->readers`/`p->writers` (incremented at lines 296-303) are never decremented. A writer whose open fails under memory pressure leaves `writers` at 1 for the life of the FIFO, so readers never see EOF; the mirror case makes writers block instead of getting EPIPE.

**"Sound" claims:** they hold as far as checked (pipe ring arithmetic and resize, `PIPE_BUF` atomicity, EPIPE/SIGPIPE/EAGAIN, `getcwd` bounds, vnode reference counting — efs3 keeps one vnode per inode, `efs3.c:764`), with one exception: the FIFO open rules hold only while allocation succeeds (see Missed).

**Verdict:** of 12 findings checked here, 6 are confirmed (6.2, 6.4, 6.5, 6.10, 6.11, 6.13), 3 partly right (6.3, 6.6, 6.12) and 3 not bugs (6.7, 6.8, 6.9; the last two match Linux). Severities were mostly inflated (6.2 and 6.5 are low), while 6.4's scope was understated. Fix first: 6.4 (an `O_APPEND`/offset lock that also covers separate opens); 6.2 (a `..` lookup on `shm_vnode` returning the devfs root); the FIFO counter leak in `fifo_open`.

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

#### Opus verification — Part 7

| # | Verdict | Sev. | Location at HEAD | Evidence |
| --- | --- | --- | --- | --- |
| 7.1 | Confirmed | high | `kernel/fs/efs3.c:524-532`; no cap in `efs3_truncate` (`:959`), `vnode_truncate` (`vfs.c:541`), `sys_ftruncate` (`syscalls.c:1024-1031`) | `bmap` maps (12 + 1024 + 1024²) × 4096 = 4,299,210,752 bytes, and only `fallocate` checks it (`:994`, EFBIG). A 5 MiB file grown with `ftruncate(fd, 1<<40)` then cut to 0 or unlinked reaches `step_start` with `j ≈ 262143`, so `outer[j]` reads about 1 MiB past the 4 KiB cache page; correction: `free_from` is bounded by `j < PTRS` (`:454`), so nothing bogus is freed — the damage is the out-of-bounds read plus thousands of no-op commits under `fs->lock`. |
| 7.2 | Partly | low | `kernel/fs/efs3.c:1165-1178`, `:1112-1118` | The ENOSPC scenario cannot happen: removing the target frees a record of at least `record_size(nl)` for the same name (`:735-737`), and first-fit `add_fn` always finds it, so `dir_add` never appends a block. What is true: any error returned after staging (here only `-EIO` from `inode_get`/`dir_iterate`) leaves `tx_error` unset, so `end_and_reap` commits half an operation. |
| 7.3 | Confirmed | low | `kernel/fs/efs3.c:1286-1287` (also `:1291`) | If `kcalloc` fails, `-ENOMEM` returns after `alloc_inode` and `alloc_block` were staged, and `TX` commits them with no inode written. The next mount's orphan scan frees the inode (`links == 0`, `:1472`), but block `b` leaks for good; the `alloc_block` failure path (`:1281-1283`) is correct. |
| 7.4 | Partly | low | `kernel/fs/efs3.c:419`, `:578`; `tools/efs3.py:390` | The kernel stays self-consistent: `free_from` frees `in->indirect` whatever the size (`:435-450`). Only fsck disagrees: append to a 48 KiB file with one free block, `bmap` allocates the indirect block, the entry fails, the inode is saved (`:932`), and `efs3.py` (which marks the indirect block only `if nb > 12`) reports "bitmap says used, tree says free". |
| 7.5 | Confirmed | low | `kernel/fs/efs3.c:597-603` | The tail of the last block is zeroed by `block_write` straight to disk while the new size is only staged. After a power cut before `tx_end` the file keeps its old size, but bytes from the new size to the block's end read as zeros (only data the caller was discarding). |
| 7.6 | Partly | low | `kernel/fs/efs3.c:366-372` | The immediate `bitmap_clear` is staged in the same transaction, so it stays atomic with the change that freed the block. Reuse in the same transaction needs an allocation after a free, which no current operation does (truncate's tail uses `bmap(..., false)`, rename's `dir_add` reuses the freed slot): latent, unreachable at HEAD. |
| 7.7 | Confirmed | low | `tools/efs3.py:322-334` | When `ind == 0` and `nb > 12` nothing is appended for the single-indirect range, so a new file grown with `ftruncate` to 1 MiB reads as 48 KiB, and with `dind` set double-indirect data comes back shifted to file block 12. `check()` is unaffected (it only collects the set of blocks). |
| 7.8 | Confirmed | low | `tools/efs3.py:343-355`, `:367-452` | `listdir` stops only on `rec == 0` and never checks `rec_len < 8`, `% 4`, overflow past the block, or `8 + name_len > rec_len`, all of which the kernel rejects with EIO (`efs3.c:622`). `check()` never verifies record tiling, `size % BLOCK`, the maximum size or duplicate names. |
| 7.9 | Confirmed | low | `kernel/fs/efs3.c:1242-1249` | Unlike `dir_iterate` (`:622`), `do_readdir` omits the `8 + name_len <= rec_len` check. A crafted record at offset 4088 with `rec_len` 8 and `name_len` 255 copies about 247 bytes from beyond the cache page into the user's dirent. |
| 7.10 | Partly | low | `kernel/fs/efs3.c:274-289` | The read failure described is practically unreachable: `journal_checksum` read every copy just before (`:273`) and at mount they are still cached (256 entries for at most 253 copies). The real hole is that `block_write` (`:276`) and `block_flush` (`:278`) results are ignored before the header is marked done: 6.1 on the replay side. |
| 7.11 | Confirmed | low | `kernel/fs/efs3.c:1181-1183` | The results of `dir_remove`/`dir_add` on `..` are discarded. Re-adding the same 2-byte name always fits, so only a read error (EIO) can fail them, and then the move commits with `..` missing or duplicated. |
| 7.12 | Confirmed | low | `kernel/fs/efs3.c:1446` | `journal_start + journal_blocks` is summed in u32, so `0xFFFFFFF8 + 16` wraps to 8 and passes `<= first_data`; `journal_start = 0` is accepted too, and `first_data`, the inode table and the bitmaps are never checked against `block_count`. Needs a corrupt or crafted image. |
| 6.1 | Confirmed | medium | `kernel/fs/efs3.c:193-214` (also `:602`) | `tx_commit` is `void` and ignores every `block_write_phys`, `block_write` and `block_flush` result: a failed in-place write at `:205` still advances the header at `:212-213`, so the transaction is never replayed and `tx_end` returns 0. A failed `block_write` also invalidates the cache entry (`block.c:118-120`), so the running system re-reads the stale on-disk block at once. |

**Missed:**
- `kernel/fs/efs3.c:268` (low, crafted image): `d->count` is limited only by `jblocks - 3`, not by the descriptor's capacity `(4096-16)/4 = 1020`; a journal larger than 1023 blocks with a matching checksum makes `journal_checksum` (`:169`) and replay read `d->blocks[]` past the 4 KiB buffer, and `d->blocks[i]` is never range-checked, so replay can overwrite any block, block 0 included. Images made by `efs3.py` (`jblocks <= 256`) are not affected.
- `kernel/fs/efs3.c:578`, `:590` (low): `pwrite` beyond the 4 GiB map limit, or a failed data `block_write`, returns `-ENOSPC` instead of `-EFBIG`/`-EIO`.

**"Sound" claims:** they hold, with one exception: "truncation step accounting" is wrong for sizes beyond the map limit (that is 7.1: `step_start` indexes `outer[j]` with no bound). The kernel and `efs3.py` compute the checksum the same way, and the `fallocate` bounds are correct (`:994`, `syscalls.c:1215`).

**Verdict:** of 12 findings, 8 are confirmed and 4 partly right; none is wrong in kind. The confirmed ones are mostly low-severity corrupt-image or out-of-memory edges, and two scenarios were wrong (7.2's ENOSPC rename cannot happen; 7.1 does not feed garbage to the free path). Severities were inflated: 7.2, 7.3, 7.4 and 7.6 drop to low, 6.1 to medium. Fix first: 7.1 (cap truncation at the map limit with EFBIG — any user can trigger an out-of-bounds kernel read and a lock stall); 6.1 with 7.10 (check I/O results, never mark a transaction done after a failure); then the rule behind 7.2, 7.3 and 7.11: set `tx_error` on every error returned after staging.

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

#### Opus verification — Part 8

| # | Verdict | Sev. | Location at HEAD | Evidence |
| --- | --- | --- | --- | --- |
| 8.1 | Confirmed | medium | `kernel/net/unix.c:129-136, 259-294` | Queued descriptors are put only in `msg_free`, run only from `usock_release` (socket vnode at zero). socketpair(a,b), send a over a (lands in b's queue) and b over b, close both: each vnode is pinned by the other's queue, so both sockets, queues and files leak forever; there is no collector. |
| 8.2 | Partly | low | `kernel/net/unix.c:115`; `kernel/proc/syscalls.c:761-762` | True that in-flight descriptors are not charged: `m->size` is `sizeof *m + len`, while each SCM_RIGHTS send kmallocs a full `SCM_MAX_FD*8` (~2 KiB) array. The real cost is about 2 MiB of uncharged kernel heap per receive queue (bounded by sndbuf, freed on close unless combined with 8.1); the "file references" are only refcount increments. |
| 8.3 | Confirmed | medium | `kernel/dev/ahci.c:131-137`; `ahci.c:204-205`; `kernel/fs/block.c:172-174` | On timeout `run_command` returns with PxCI bit 0 set and the port running (no ST clear, no reset, no wait for CR); callers then free (`read_sector`, IDENTIFY page) or reuse (`block_read`'s cache page) the buffer, so a late DMA corrupts memory and the next command rewrites the same slot. Needs a hung device, hence medium, not high. |
| 8.4 | Not a bug | — | `kernel/main.c:226-227` vs `main.c:237, 241` | `lapic_timer_start` and `cpu_sti` run before `mount_root_file_system` (which calls `ahci_init`) and `keyboard_init`, so `time_ms()` advances during every AHCI wait. The `sched_ticks() &&` guard in `wait_reg` only matters before the timer starts, where no call happens. |
| 8.5 | Not a bug | — | `kernel/dev/ahci.c:148-154`; `kernel/fs/block.c:60, 172` | The only callers of `dev->read`/`dev->write` pass a fixed 8 sectors (4 KiB), so the `(u16)` cast, the `count*512` overflow and the 4 MiB PRD limit are unreachable. A latent limit worth an assertion, not a bug today. |
| 8.6 | Confirmed | medium | `kernel/dev/keyboard.c:98` | `while (inb(0x64) & 1) inb(0x60);` is unbounded: on a legacy-free machine port 0x64 floats to 0xFF and boot spins forever after the root mount; it does not depend on the timer tick. QEMU and VirtualBox always emulate an i8042, so only real hardware hits it. |
| 8.7 | Confirmed | low | `kernel/dev/pci.c:33-38, 89-91` | `pci_write16(0x04)` reads the command/status dword and writes it all back, clearing any set write-1-to-clear status bits (master abort, parity). Only diagnostics are lost; the command bits are set correctly. |
| 8.8 | Not a bug | — | `kernel/dev/pci.c:19-27` | The only users of CF8/CFC are `pci_scan` and `ahci_init`, both on the boot thread (`main.c:66-67`); no other thread touches PCI config space. A lock is needed only if a later driver probes from another thread. |
| 8.9 | Partly | low | `kernel/dev/pci.c:50` | Devices past 64 stay out of the table, so `pci_find_class` cannot find them (a late AHCI controller would cause the "no SATA disk" panic). Not silent, though: `add` still logs each one to serial (`pci.c:51-54`). |
| 8.10 | Partly | low | `kernel/dev/ahci.c:185`; `ahci.c:118-119, 125-126, 166-169` | The fixed 0x1100 map is correct (0x100 + 32×0x80 covers 32 ports). CAP.S64A is never checked and the PMM hands out RAM above 4 GiB (`pmm.c:43-46`), so a 32-bit-DMA HBA would truncate addresses (not the case on QEMU or VirtualBox). |
| 8.11 | Not a bug | — | `kernel/net/unix.c:1177` | True that `rcvbuf` is only stored and reported, but Linux's af_unix ignores `sk_rcvbuf` too: flow control uses the sender's `sk_sndbuf` and `max_dgram_qlen`. This code mirrors that at `unix.c:461, 512, 558`. |
| 8.12 | Not a bug | — | `kernel/net/unix.c:820-823`; `net.h:74-77`; `kernel/proc/syscalls.c:530-536` | `get_sockaddr` zero-fills a 129-byte `data` array, so with len 110 `strlen` stops at `data[110]` and `na.len` = 111 fits. Linux's `unix_mkname_bsd` also reports 2 + strlen + 1 = 111 for a 108-byte path, and `put_addr` truncates the copy to the user's buffer. |
| 8.13 | Not a bug | — | `kernel/net/unix.c:437-490`; `kernel/proc/syscalls.c:807` | Linux's `unix_stream_sendmsg` sends nothing for len 0 and destroys the scm; unix(7) requires at least one byte to pass ancillary data on a stream socket. This matches Linux, and `do_sendmsg` puts the unsent descriptors (no leak). |
| 8.14 | Not a bug | — | `kernel/net/unix.c:181-197`; `syscalls.c:729-741`; `unix.c:678-680, 1091-1099` | Every caller sets `um.len` to exactly the sum of the clamped iovec lengths (`get_msg`), and the single-buffer paths use `len` = `v.len`. Sends copy exactly `len` and receives at most `len`, so the cursor cannot pass `iovcnt`. |

**Missed:**
- `kernel/dev/ahci.c:133, 140-144` (medium): after a task-file error (IS.TFES) nothing recovers the port (clear ST, wait for CR, clear SERR/IS, set ST). Per AHCI §6.2.2 the HBA stops and leaves PxCI set, so the next command's `wr(PX_IS, ~0)` hides TFES and that command waits 5 s for a timeout: one media error on real hardware fails every later I/O to the disk (whether QEMU clears CI itself was not checked).
- `kernel/dev/ahci.c:198-206` (low): a failed IDENTIFY leaves the port's command page allocated (leak) and the port started, and the next port reuses `ports[port_count]`; if IDENTIFY timed out, `id_phys` is freed with the DMA possibly pending (8.3 at boot).
- `kernel/proc/syscalls.c:531` (outside this part; see Part 5): `get_sockaddr` checks `(u32)len > SOCKADDR_MAX` but `memcpy`s the full 64-bit `len` into the on-stack `struct sock_addr`, so `bind`/`connect` with addrlen `0x1_0000_000A` overflows the kernel stack if `user_ok` accepts the range.

**"Sound" claims:** they hold. Reference counting across backlog, accept and `socketpair` unwinding is consistent. User copies (`cur_copy`) happen only after `irq_restore`, and every `sock_wait` sits in a loop that re-checks its condition. Peeked descriptors take new references, and the AHCI page layout meets the alignment rules (CLB at 0, FIS at 1024, table at 2048).

**Verdict:** weak for this part. Of 14 findings, 4 are confirmed, 3 partly right and 7 not bugs: three wrongly claim a Linux difference (8.11–8.13), and three fall apart on reading the callers or the init order (8.4, 8.5, 8.8). Severities were inflated: 8.2 and 8.3 are not high, and 8.6 hangs only on real hardware. Fix first: the unbounded drain loop (8.6); AHCI timeout and error recovery (8.3 plus the missed TFES recovery: stop and reset the port before freeing the buffer); the `SCM_RIGHTS` cycle leak (8.1).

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

#### Opus verification — Part 9

| # | Verdict | Sev. | Location at HEAD | Evidence |
| --- | --- | --- | --- | --- |
| 9.1 | Confirmed | high | `programs/sh/sh.c:448-453, 586`; `kernel/main.c:270-274` | When `execvp` fails, `run_line` returns 1, `main` returns 127, `run_program` returns a value ≥ 0, the kernel loop ends and `system_poweroff()` runs. POSIX says an interactive shell must not exit when `exec` fails, so `exec lss` turning the machine off is wrong. |
| 9.2 | Partly | medium | `kernel/dev/tty.c:597-599` | The page cannot be "not faulted in yet": `sys_ioctl` calls `user_ok(arg, 36, false)` (`syscalls.c:487`), which brings it in with interrupts on. The only trigger is a sibling thread's `munmap`/`MADV_DONTNEED` between `syscalls.c:487` and `tty.c:597`: then `kernel_user_fault` (IF=0) takes `mm->lock`, maps a zero page and kills with SIGSEGV, leaving `tty.tio` all zeros — and if the unmapping thread is preempted holding `mm->lock`, the mutex sleeps with the console spinlock held and the next `console_lock` spins forever with IF=0, hanging the machine. Fix direction stands: copy into a kernel `struct ktermios` before `console_lock`. |
| 9.3 | Partly | low | `programs/sh/sh.c:570-579` | True that every read error except EINTR is retried silently. With EAGAIN the shell polls every 100 ms (`usleep`) and still returns lines once ready (`tty.c:495-517`), so it stays usable (a 10 Hz poll, not a hang); a permanent error (EBADF) is a silent endless loop. |
| 9.4 | Confirmed | low | `programs/sh/sh.c:252` | `"%.*s"` with `len == 0` prints none of `"."`, so an empty entry builds `/name`. The default `PATH=/apps:/system/bin` (`process.c:43`) has no empty entry, so it matters only when the user sets PATH. |
| 9.5 | Confirmed | medium | `programs/sh/sh.c:354-363` | Only `argv[1]` (and `argv[2]` for `mv`) is used, with no warning about the rest. Worst case: `mv a b dir` runs `rename("a","b")` and silently overwrites `b`, where POSIX moves both into `dir`. |
| 9.6 | Confirmed | low | `programs/sh/sh.c:405, 458` | `argc < ARGS_MAX - 1` stops at 63 words with no message. The `>` test then looks at the last two words kept, so a redirect after word 63 is lost. |
| 9.7 | Confirmed | low | `programs/sh/sh.c:470-478` | If `fcntl(F_DUPFD_CLOEXEC)` fails (EMFILE), `dup2(out, 1)` still runs, the restore block is skipped and `out` is never closed. From then on the shell's own stdout goes to the file. |
| 9.8 | Confirmed | low | `kernel/dev/tty.c:347-350` (with `211-219`) | `input_quiet` appends bytes without setting `tty.cells[]`, and `reset_line` never clears it, so stale widths remain; if ECHO is turned back on while ICANON stays set, `backspace()` steps over the stale counts. Most callers use TCSAFLUSH, which resets the line, so it is rare. |
| 9.9 | Confirmed | low | `kernel/dev/tty.c:291-296` (callers `324-325, 342, 369, 396-397, 411`) | `push_ready` drops bytes once the ring is full, with no signal to anyone. A dropped `'\n'` merges two lines; Linux n_tty keeps room for the line end. |
| 9.10 | Confirmed | low | `programs/sh/sh.c:200, 213-216` | A second Ctrl+Z overwrites `stopped_pid`, and the first job stays stopped and out of reach of `fg`. The one-job limit is documented, but losing the first job silently is the defect. |
| 9.11 | Confirmed | low | `programs/sh/sh.c:376-399, 423-424` | `expand` copies the value into the current word, so `$VAR` is not field-split. A real POSIX deviation for a deliberately small shell; the file header does not promise splitting. |
| 9.12 | Confirmed | low | `programs/sh/sh.c:458` | `split` removes the quotes, so `echo '>' f` reaches the redirect test as `echo`, `>`, `f` and opens `f` for writing. |
| 9.13 | Confirmed | low | `programs/sh/sh.c:305-323, 370` | `vars`/`nvars` are passed only to `run()`, so every built-in ignores `NAME=VALUE` prefixes: `FOO=1 env` does not show FOO (see Missed 1). |
| 9.14 | Partly | low | `kernel/dev/tty.c:388-414` | The echoing canonical editor does hard-code `0x08/0x7F`, `0x04` and `'\n'/'\r'`, and VKILL is not implemented. The `VINTR = 0` half cannot happen: `tty_input` is called only from `keyboard.c`, which never sends a NUL (`keyboard.c:77`). |
| 9.15 | Not a bug | — | `kernel/dev/tty.c:438` | TIOCSPGRP writes `tty.fg` without the console lock (`tty.c:574`), so reading it under the lock would change nothing. Either group is a valid ordering, the same as the key arriving a moment earlier or later. |
| 9.16 | Unverifiable | low | `kernel/dev/tty.c:684-718` | A timing ratio (135 %, minimum of 6 tries) on a test-only path (`test=tty`). Only repeated runs under host load would show whether it is flaky. |

**Missed:**
1. `programs/sh/sh.c:323` (low-medium): the built-in `env` hides `/system/bin/env` and ignores all its arguments, so `env -i prog` or `env FOO=1 python3 x.py` at the prompt prints the environment, runs nothing and returns 0. `#!/usr/bin/env` goes through the kernel and is not affected.
2. `programs/sh/sh.c:448-453` (low): `exec` is handled before the redirect is parsed (`458`), so `exec prog > log` passes `>` and `log` to `prog` as arguments.
3. `user/lib/libc.c:113-116` (low, latent): `put_number` adds `'-'` after padding, so `%05d` of -5 prints `000-5`, and `-` (left-align) is ignored for numbers. The library is still built for the `user/*.elf` programs (`tools/build.py:154`).

**"Sound" claims:** they hold: the child runs `setpgid`/`tcsetpgrp` with SIGTTOU still ignored and resets the signals afterwards (`sh.c:277-281`); `wait_job` is correct; the termios defaults match Linux (cflag `0xBF`, the cc array); nothing contradicts the ring/history/split bounds, `VMIN`/`VTIME`, `TIOCSCTTY` or `env`'s 125/126/127 codes.

**Verdict:** of 16 findings, 11 are confirmed, 3 partly right, 1 not a bug and 1 unverifiable. Most severities were inflated (9.3 and 9.4 are low), and 9.2's mechanism was wrong (`sys_ioctl` already faults the page in), though its real trigger — a sibling thread's `munmap` — can still hang the machine. Fix first: 9.1 (a failed `exec` powers the machine off); 9.2 (copy termios before `console_lock`); 9.5's `mv a b dir` overwrite together with the built-in `env` that ignores its arguments.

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

#### Opus verification — Part 10

| # | Verdict | Sev. | Location at HEAD | Evidence |
| --- | --- | --- | --- | --- |
| 10.1 | Confirmed | medium | `tests/posix/posixtest.c:500-502` | `double x = 1.5;` is a plain local whose address is never taken, compared against literal constants, so at `-O2` clang folds `x * 2 == 3.0` to true across the opaque `raise()`. The handler `on_usr2` does not touch the FPU either, so nothing checks that XMM/x87 state survives signal delivery (the SE4 MXCSR test checks only the frame's MXCSR). |
| 10.2 | Not a bug | — | `tools/vm.py:58-60`; `kernel/proc/selftest.c:87-94, 111` | The kernel waits for the dynamic `/apps/posixtest`, prints `FAILED` and panics on any nonzero exit, and posixtest returns 1 on any failure. `vm.py` forbids `FAILED`, `PANIC` and `  FAIL ` and requires `POSIX self-test passed`, so a broken dynamic run cannot pass. |
| 10.3 | Confirmed | medium | `tools/vm.py:686-694` | Only `Result: SUCCESS` is checked. In 3.14 regrtest `no_tests_run()` is false as soon as anything is skipped (`libregrtest/results.py:57-59`), so a module skipped whole, or whose tests are all skipped, reports SUCCESS; the run/skip counts are only printed in the table. |
| 10.4 | Partly | low | `tools/vm.py:373-378` | The fixed 0.8 s sleep before `pixels()` is real, but a late redraw shows the prompt or an intermediate edit, which differs from the reference row. The result is a flaky false failure, never a false pass. |
| 10.5 | Confirmed | low | `tests/posix/posixtest.c:1643-1657`; `tools/vm.py:424-425` | `xyz` must reach the guest inside `sleep(3)`; keys delayed past the `TCSAFLUSH` are read within `VTIME` = 0.5 s and the expectation `got 0 bytes` fails. Flaky, not a false pass. |
| 10.6 | Unverifiable | — | `tools/vm.py:463-472` | `close()` kills QEMU right after `TEST_OK boot complete`; afterwards `kernel/main.c:268-272` only starts the shell, and there is no writeback thread. To settle it, check whether shell start-up or the block cache writes after the marker; the host check (`replay=False` plus fsck) would turn such a race into a false failure, not a pass. |
| 10.7 | Confirmed | low | `tools/vm.py:883` | `ok, text, problems = fn()` has no `try`, so an exception in any session test ends `main` before the other tests and the summary. Only the cpython test catches its own exceptions (line 696). |
| 10.8 | Partly | low | `tools/vm.py:478, 538` (also 527) | `persistence_test` and `powercut_test` call `os.remove` outside any `finally`, so an exception leaves the image behind. The shell test does remove its image in `finally` (line 452). |
| 10.9 | Not a bug | — | `tools/vm.py:437` | The ignored wait only synchronises before the screenshot. If the prompt never came back, the `exit` checks right after (`Shutting down...` printed, QEMU exited) report the failure. |
| 10.10 | Confirmed | low | `tools/vm.py:206` | `screenshot()` hard-codes port 45454 and ignores `OPALINE_MONITOR_PORT` (default 45455). Two checkouts running `screenshot` at once collide, which the variable exists to prevent. |
| 10.11 | Confirmed | low | `tools/vm.py:231-236, 274-281` | `KEYS` has no `! # % @ ~ ^ <`, so `self.KEYS[ch]` raises KeyError on them. Worse, any `<` followed later by `>` is taken as a key name (`a < b > c` sends the key " b "). |
| 10.12 | Confirmed | low | `tests/posix/posixtest.c:2330-2340` | The check verifies only that `itimer-child` exits 6 (the timer survived `execve`). Nothing observes that the 30 s timer stops when that process exits, though the label claims it. |
| 10.13 | Unverifiable | — | `tests/posix/posixtest.c:2278-2285` | A 50 ms period over 400 ms gives about 8 firings, and the 5–10 bound tolerates three coalesced or missed signals: a bound, not a defect. Only VirtualBox flake history would show whether it is too tight. |
| 10.14 | Not a bug | — | `tests/python/cpython_tests.txt:97` | `SelectorEventLoopUnixSockSendfileTests.make_socket` creates `socket.AF_INET` sockets and `prepare()` binds `socket_helper.HOST` (`Lib/test/test_asyncio/test_unix_events.py:500-519`). Every test in the class needs AF_INET. |
| 10.15 | Not a bug | — | `tests/python/cpython_tests.txt:80` | `TestSendfile.asyncSetUp` starts a server on `socket_helper.HOSTv4` and connects with a default (AF_INET) socket for every test (`Lib/test/test_os.py:3925-3932`). Ignoring the whole class is exact. |

**Missed:** `tools/vm.py:204-219` (low): `screenshot()` never deletes `out` before the `screendump`, so its `os.path.isfile(out)` check cannot fail once a previous run left the file; a failed screendump then reports OK with a stale image.

**"Sound" claims:** they hold for what was checked: `POSIXTEST_OK` printed only with zero failures, the power-cut test requires `replays > 0`, failure markers forbidden in the boot tests, the cpython harness's per-machine `except` keeps the other machines' results. Note that `tools/vm.py` did not change after `0fe62de`.

**Verdict:** of 15 findings, 7 are confirmed, 2 partly right (10.4, 10.8), 4 not bugs (10.2, 10.9, 10.14, 10.15) and 2 unverifiable (10.6, 10.13). The severities of 10.4–10.6 were inflated: none of them can turn a failure into a pass. Fix first: make the FPU-after-handler check real (a `volatile` operand and a handler that clobbers XMM) (10.1); make the cpython harness reject modules that ran no tests (10.3).

## Cross-cutting themes (Haiku original)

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
- Nothing was executed, by Haiku or by Opus: no reproducers, no negative gates. Every verdict is from
  reading the code at `0db6f9f`.
