# OpalineOS — E8 plan (compositor, renderer and input)

As of 2026-12-05 · before E8 · kernel 0.7.0-e7 · status: **plan agreed, no code written**, pushed to GitHub on 2026-12-05 (`7f1ab4a`); E8 starts now

## Summary

Before writing any code for E8, the project owner asked to see what the stage requires. This report records
what E8 must deliver, what the system already has, the gaps found in the code and in the documents, the
design decisions the owner took (with the alternatives that were weighed), and the plan in seven
sub-stages. The decisions are in `project.md`, sections 3.1, 5.1 and 5.2; two questions remain in its
section 3.2. Only documents changed.

## The goal

From `project.md`, section 8: **compositor + renderer** (alpha, relief with cached shadows, TrueType with
fallback fonts) **+ input** (mouse; keyboard with the US, US-International and ABNT2 layouts, dead keys).
Done when **a relief window can be dragged at 60 fps and typing "ação, über, ñ" works**.

Rules from the rest of the documents that bind E8: the compositor runs in user space and each window draws
into its own shared buffer (a frozen window does not freeze the screen); everything is drawn in software, in
C with SIMD; relief shadows are pre-blurred and cached in 9 slices; 60 fps when dragging at 1920×1080 in the
VM; Inter with Noto fallback (`project.md` 7.3); "Python describes, the compositor executes"
(`opaline-relief.md` §1). The `opaline.relief` toolkit itself is E9.

## What exists today

- Screen: the GOP framebuffer, mapped write-combining; `kernel/dev/fb.c` (fill, alpha mask, scroll, move) is
  used only by the kernel's UTF-8 text console, with a DejaVu Sans Mono bitmap font.
- Keyboard: `kernel/dev/keyboard.c`, PS/2, US layout, polled every 10 ms by a kernel thread.
- Processes, `fork`/`execve`, threads, `futex`, `mmap` with real `MAP_SHARED`, AF_UNIX sockets with
  `SCM_RIGHTS` (hardened in E7.12 with the compositor in mind), `poll` and `select`.
- CPython 3.14.7 with `ctypes` and C extensions (for E9).
- `tools/vm.py` types in QEMU (`sendkey`), reads the screen's pixels (`screendump`) and runs VirtualBox.

## Gaps found

| # | Gap | Resolution | Where |
|---|---|---|---|
| 1 | The client–compositor transport was described three ways: syscalls from 1000 (`project.md` 3.1), unix sockets with `SCM_RIGHTS` (the E7.12 note), "shared memory + command queue" (`opaline-relief.md` §1) | Decision 1 below; both documents updated | this change |
| 2 | `/dev/shm` is a directory of the root EFS3 (`/tmp/.shm`), so shared buffers there are disk files; there is no `memfd_create` | `memfd_create` (Linux 319), anonymous shared memory. Its size bounds the page array, which also settles E7.16's open point for this use. A real tmpfs later | E8.3 |
| 3 | No I/O APIC driver and no MADT parsing; the keyboard is polled | MADT + I/O APIC, keyboard and mouse by interrupt | E8.1 |
| 4 | The keyboard has no event layer: it writes text straight into the terminal, has no Alt, AltGr, Super, right Ctrl or the two extra ABNT2 keys, drops key releases and throws mouse bytes away | scan code → evdev key code → events; the terminal gets text through the layouts | E8.1, E8.2 |
| 5 | `project.md` §5 said SSE/AVX, but the kernel saves only the SSE state (`fxsave`); AVX needs XSAVE | text corrected to SSE2; the kernel sets the CR4 SSE bits itself (review 2.10) | this change; E8.1 |
| 6 | 60 fps at 1920×1080 is the target, but QEMU here runs without acceleration (TCG), both VMs have 1 CPU and 512 MB, and the boot prefers 1280×800 | the criterion is measured in VirtualBox with `video=1920x1080`, from the compositor's own frame times; QEMU runs the functional tests | this change |
| 7 | The rasterizer was left open ("own or FreeType") | decision 2 below | this change |
| 8 | `vm.py` has no mouse helper, `type()` knows only US key names (ABNT2 needs `ro` and `kp_comma`, AltGr is `alt_r`), and VBoxManage cannot inject the mouse | mouse helpers and raw key names; an in-guest synthetic drag for the VirtualBox measurement | E8.1, E8.7 |
| 9 | `opaline-relief.md` §22 still listed the dark theme as open, though `project.md` 6.1 has its tokens since 2026-11-26 | marked as decided | this change |

## Decisions (2026-12-05)

### 1. Client–compositor protocol: unix socket + `memfd` + our own protocol

The app connects to a unix socket, creates each window buffer with `memfd_create` and passes it with
`SCM_RIGHTS`; after that only small messages flow (create window, buffer ready with its damaged area, move;
events back: keys, pointer, focus, close). Messages follow Wayland's wire layout (object, opcode, size,
arguments), so a bridge stays possible.

Weighed and set aside:
- **Own syscalls (from 1000):** would move part of the compositor into the kernel, against "compositor in
  user space"; more kernel code and attack surface; Python would need `ctypes` per call, and `asyncio`
  would still need a descriptor to wait on.
- **Real Wayland (libwayland):** its server event loop needs `epoll`, `timerfd`, `signalfd` and `eventfd`,
  none of which the kernel has; the build needs `wayland-scanner` on Windows with expat; the relief look
  would need our own extensions anyway; GTK and Qt are out of scope, so little is gained.
- **A command ring in shared memory:** the fastest, but the compositor must defend itself against an app
  writing garbage into it, and it cannot pass descriptors. Kept as a possible optimization if the socket
  ever becomes the bottleneck.

### 2. Font rasterizer: our own

In C: `cmap`, `glyf`/`loca` (quadratic outlines, composite glyphs), `hmtx`, and GPOS pair kerning (Inter keeps
its kerning in GPOS, not in the legacy `kern` table). Coverage-area antialiasing, no hinting (text at
12–14 px is a little softer than hinted text), no variable fonts. Fonts are outside data (apps, `pip`), so
every read is bounds-checked and the parser is tested with corrupted files. In E12 HarfBuzz shapes and this
rasterizer keeps drawing; HarfBuzz is C++, and no C++ runtime is ported yet.

Weighed and set aside:
- **FreeType:** best quality (hinting, variable fonts), fuzzed by OSS-Fuzz, the natural base for HarfBuzz;
  one more port to keep, and it would still need our own GPOS kerning until E12.
- **stb_truetype:** quickest to integrate, but no hinting or variable fonts, and its author warns against
  untrusted font files.

### 3. Font files

Static **Inter** Regular (400) and SemiBold (600), TTF; **Noto Sans Symbols 2** and **Noto Sans Math** as
fallback; a character no font has is drawn as a box with its hexadecimal code. Complex scripts, CJK and emoji
stay in E12. The variable Inter was set aside: it needs `gvar`/`HVAR` in the rasterizer. A monospace font
for the Terminal app is E10's question.

### 4. The other decisions (taken as recommended)

Input as Linux evdev (`/dev/input/eventN`); keyboard layouts as data files shared by the compositor and the
kernel's text terminal; the app draws its title bar and the compositor moves the window; a LGPL drawing
library in `system/render/` for both the compositor and `_relief`; the compositor started from the shell in
E8 (graphical boot in E9); relative PS/2 mouse (absolute pointer later); SSE2; animations described from
Python are E9, with room kept in the protocol.

## Plan

| Sub-stage | What | Done when |
|---|---|---|
| E8.1 | Kernel input: MADT + I/O APIC, PS/2 keyboard and mouse by interrupt, evdev devices; `vm.py` mouse and raw-key helpers | a test program reads the right keys and motion (QEMU `sendkey`/`mouse_move`/`mouse_button`, VirtualBox `keyboardputscancode`) |
| E8.2 | US, US-International, ABNT2 and dead keys, also in the text terminal | "ação, über, ñ" typed in the shell arrives as the right UTF-8 in all three layouts |
| E8.3 | `/dev/fb0` with write-combining `mmap`, the console giving the screen up and back, `memfd_create` | a program paints the screen and exits, and the console comes back whole |
| E8.4 | Drawing library: shapes, alpha, cached relief shadows, SSE2 | elevations −2 to 5 match reference images, on Windows and in the system |
| E8.5 | Own rasterizer, Inter, Noto fallback, glyph cache, combining marks | "ação, über, ñ, Ελληνικά, Русский" renders sharp; the parser survives corrupted fonts |
| E8.6 | Compositor: socket, protocol, window stack, focus, cursor, window shadow, damage tracking, occlusion, 60 Hz loop | two test windows overlap and move; killing an app does not take the compositor down |
| E8.7 | Demo app in C: relief window with title bar, button and text field | E8's criterion: drag under 16 ms per frame (VirtualBox, 1920×1080) and "ação, über, ñ" typed into the field (QEMU) |

## Pending E7 work and E8

Read against the Opus verdicts of [`code-review-2026-11-28.md`](code-review-2026-11-28.md):

- **E7.17:** four findings sit in the files E8.1 rewrites: 8.6 (unbounded i8042 drain in `keyboard_init`),
  2.7 and 2.8 (ACPI table lengths, in `acpi.c`, where MADT parsing goes), 2.10 (CR4 SSE bits). The rest
  (AHCI timeouts and error recovery, PCI, NMI, bootloader, GPT) is real-hardware work.
- **E7.18** (console and terminal) shares `console.c` and `tty.c` with E8.2 and E8.3 but does not block E8.
- **E7.13** (shell) and **E7.15** (processes and signals) are independent of E8.
- **E7.19** (build and tests): a new port or build step must track its own script and headers (findings
  1.4, 1.12); E8 also edits `vm.py`.
- **3.F2 and 5.2** do not affect E8: the compositor maps the `memfd` itself and the kernel only copies small
  messages. Their deadline was the end of E7.

## Order with E7 (decided 2026-12-05)

The project owner decided that **E8 starts now**, before the remaining E7 sub-stages. Findings 8.6, 2.7, 2.8
and 2.10 move from E7.17 into E8.1; the rest of E7.17 goes before E13 and E7.18 before E10
([`e7-substages.md`](e7-substages.md) updated).

## Open for the project owner

The new deadline of 3.F2 and 5.2, in `project.md` 3.2. Recommended: **before E11**, as a sub-stage of its own.
The fix is a user-memory copy that can fail (an exception table, as Linux does) and file operations that are
told when a buffer is user memory. E11 brings the TCP/IP stack, with many new copy paths that would otherwise
be written the old way and converted later, and E12 tests musllinux binaries, which expect Linux's `EFAULT`.
Until then, E8's new system calls copy user memory at their entry, so the later change stays local. This
replaces the first recommendation (before E13): real hardware has nothing to do with this finding.
