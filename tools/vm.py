# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The OpalineOS authors
"""Runs and tests OpalineOS in QEMU and VirtualBox.

    python tools/vm.py run [qemu|vbox] [--cmdline "..."]   # open a window (default: qemu)
    python tools/vm.py test [qemu|vbox|all]                # automated boot tests (default: all)
    python tools/vm.py test qemu --only boot,shell         # only the named cases
    python tools/vm.py screenshot OUT.png [--cmdline "..."] # QEMU screenshot once the kernel is up

Each test boots an image headless, reads the serial port (COM1) and checks
for expected and forbidden text. It prints TEST_OK / TEST_FAILED per test.
Only machines started by this script are stopped. The normal image boots straight to the shell;
the tests that check the boot self-tests boot with "selftest" on the command line (SELFTEST).
"""
import argparse
import os
import re
import shutil
import socket
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build  # noqa: E402

ROOT = build.ROOT
BUILD = build.BUILD
IMAGE = build.IMAGE
VMDK = build.VMDK

QEMU_DIRS = [r"C:\Program Files\qemu"]
VBOX_DIRS = [r"C:\Program Files\Oracle\VirtualBox"]
VM_NAME = "OpalineOS"
# The command-line word that makes the kernel run its boot self-tests (memory, scheduler, user
# space, files, POSIX) before the shell; a normal boot skips them. Every test below that checks
# their markers, or boots the way the tests always have, passes it.
SELFTEST = "selftest"
# Seconds a test may take until the kernel reports it finished. A boot with SELFTEST runs the
# whole POSIX test (twice) before the shell or a test=... step: 30-40 s in QEMU and close to
# 4 minutes in VirtualBox (measured). The limits leave 2.5-4 times that, for a busy host; a
# test that ends (or panics) returns at once, only a hang waits this long.
QEMU_TIMEOUT = 120
VBOX_TIMEOUT = 600

# (name, emulator, command line or None, text that must appear, text that must not appear[,
#  extra QEMU arguments])
BOOT_OK = "TEST_OK boot complete"
PANIC_END = "The system has stopped."
SELFTEST_OK = "Boot self-tests passed (OpalineOS "

# What a boot without SELFTEST must not do: run the self-tests or print their information.
FAST_BOOT_FORBID = ["PANIC", "FAILED", "Hello, OpalineOS!", "Breakpoint (#BP)", "self-test passed",
                    "TEST_OK E", "usertest", "fstest", "posixtest", "crashed:", SELFTEST_OK]

TESTS = [
    # the normal image (build/opaline.img, no command line) goes straight to the shell
    ("fast-boot", "qemu", None, ["Root file system: EFS3", " ready.", BOOT_OK], FAST_BOOT_FORBID),
    ("fast-boot", "vbox", None,
     ["Root file system: EFS3", " ready.", BOOT_OK, "opaline:/home$ ", "Shutting down..."],
     FAST_BOOT_FORBID + ["the VM did not power off"]),
    # review finding 8.6: a machine without an i8042 (port 0x64 reads 0xFF) boots without a keyboard
    ("no-i8042", "qemu", None, ["PS/2 controller: none", "Root file system: EFS3", " ready.", BOOT_OK],
     FAST_BOOT_FORBID, ["-machine", "i8042=off"]),
    ("boot", "qemu", SELFTEST,
     ["Hello, OpalineOS!", "Olá, mundo! Ação", "Breakpoint (#BP)", "no-execute on",
      "Memory self-test passed", "TEST_OK E2 memory",
      "Timer: local APIC", "Threads A and B alternating without yielding: ABAB",
      "Scheduler self-test passed", "TEST_OK E3 scheduler", "TEST_OK E8 interrupts", "TEST_OK E8 layouts",
      "usertest: write() from ring 3 works", "usertest: all checks passed",
      "Olá do espaço de usuário! Hello from user space (3/3)",
      'Process "crashnull"', "crashed: Page fault (#PF)", "address 0x0000000000000000",
      'Process "crashpriv"', "crashed: General protection fault (#GP)",
      'Process "crashkernel"', "address 0xffffffff80000000",
      "The process was stopped (exit code 139). The system continues.",
      "User-space self-test passed", "TEST_OK E4 userspace",
      "Disk sata0:", "Root file system: EFS3", "EFS3 self-test passed", "persist:", "fstest: all checks passed",
      "TEST_OK E5 files",
      "posixtest (/apps/posixtest): musl", "posixtest (/apps/posixtest-static): musl",
      "POSIXTEST_OK /apps/posixtest-static", "POSIX self-test passed", "TEST_OK E6 posix",
      SELFTEST_OK, BOOT_OK],
     ["PANIC", "FAILED", "  FAIL ", "unexpected interrupt", "this must not happen"]),
    ("stack-overflow", "qemu", f"{SELFTEST} test=stackoverflow",
     ["PANIC: Double fault (#DF)", 'Thread: "overflow"', "Cause: kernel stack overflow", PANIC_END],
     [BOOT_OK]),
    ("thread-fault", "qemu", f"{SELFTEST} test=threadfault",
     ["PANIC: Page fault (#PF)", 'Thread: "faulty"', "CR2=0x0000000000000000", PANIC_END],
     [BOOT_OK]),
    ("page-fault", "qemu", f"{SELFTEST} test=pagefault",
     ["PANIC: Page fault (#PF)", "CR2=0xffffc00000000000", "not-present page on read in kernel mode",
      "Stack trace:", PANIC_END],
     [BOOT_OK]),
    ("null-pointer", "qemu", f"{SELFTEST} test=null",
     ["PANIC: Page fault (#PF)", "CR2=0x0000000000000000", "not-present page on read", PANIC_END],
     [BOOT_OK]),
    ("write-protect", "qemu", f"{SELFTEST} test=wp",
     ["PANIC: Page fault (#PF)", "protection violation on write in kernel mode", PANIC_END],
     [BOOT_OK]),
    ("no-execute", "qemu", f"{SELFTEST} test=nx",
     ["PANIC: Page fault (#PF)", "protection violation on instruction fetch", PANIC_END],
     [BOOT_OK]),
    ("double-free", "qemu", f"{SELFTEST} test=doublefree",
     ["PANIC: kfree: double free of", PANIC_END],
     [BOOT_OK]),
    ("invalid-opcode", "qemu", f"{SELFTEST} test=ud",
     ["PANIC: Invalid opcode (#UD)", PANIC_END],
     [BOOT_OK]),
    ("divide-error", "qemu", f"{SELFTEST} test=divide",
     ["PANIC: Divide error (#DE)", PANIC_END],
     [BOOT_OK]),
    # E7.10: a fault on user memory with a spinlock held (interrupts off) is not served: it could sleep
    ("irq-fault", "qemu", f"{SELFTEST} test=irqfault",
     ["PANIC: Page fault (#PF)", 'Thread: "irqfault"', "CR2=0x0000000000001000",
      "Cause: user memory touched with interrupts off", PANIC_END],
     [BOOT_OK, "this must not happen"]),
    # SE4: one key typed at the start of a long line costs about one write of what it redraws
    ("tty-echo", "qemu", f"{SELFTEST} test=tty",
     ["tty: a key at the start of a 1006-byte line", BOOT_OK],
     ["FAILED", "PANIC"]),
    ("boot", "vbox", SELFTEST,
     ["Hello, OpalineOS!", "Olá, mundo! Ação", "Memory self-test passed", "TEST_OK E2 memory",
      "Threads A and B alternating without yielding: ABAB", "Scheduler self-test passed",
      "TEST_OK E3 scheduler", "TEST_OK E8 interrupts", "TEST_OK E8 layouts", "usertest: all checks passed",
      "User-space self-test passed",
      "TEST_OK E4 userspace", "Disk sata0:", "EFS3 self-test passed", "fstest: all checks passed", "TEST_OK E5 files",
      "POSIXTEST_OK /apps/posixtest-static", "POSIX self-test passed", "TEST_OK E6 posix", SELFTEST_OK, BOOT_OK,
      "ACPI: power off via PM1a control port", "Shutting down..."],
     ["PANIC", "FAILED", "  FAIL ", "unexpected interrupt", "this must not happen", "the VM did not power off"]),
]
POWERCUT_OK = "TEST_OK powercut"
DONE_MARKERS = [BOOT_OK, PANIC_END, POWERCUT_OK]


def find(name, dirs):
    found = shutil.which(name)
    if found:
        return found
    for d in dirs:
        cand = os.path.join(d, name + ".exe")
        if os.path.isfile(cand):
            return cand
    sys.exit(f"ERROR: '{name}' not found.")


def need_image():
    if not os.path.isfile(IMAGE):
        sys.exit("ERROR: build/opaline.img not found. Run: python tools/build.py")


def image_for(cmdline):
    """The normal image, or a variant with CMDLINE.TXT. All variants share one file
    (build/variant.img), so a test run does not leave a 512 MiB image per test behind."""
    need_image()
    if cmdline is None:
        return IMAGE
    for name in os.listdir(BUILD):   # images from older versions of this script
        if name.startswith("variant-") and (name.endswith(".img") or name.endswith(".cmdline.txt")):
            os.remove(os.path.join(BUILD, name))
    path = os.path.join(BUILD, "variant.img")
    build.make_image(path, cmdline)
    return path


def read_log(log):
    if not os.path.isfile(log):
        return ""
    with open(log, "rb") as f:
        return f.read().decode("utf-8", errors="replace")


def wait_for_done(log, alive, timeout=QEMU_TIMEOUT):
    """Waits until the kernel reports it finished (or panicked), the machine stops, or time runs out."""
    deadline = time.time() + timeout
    while time.time() < deadline:
        text = read_log(log)
        if any(m in text for m in DONE_MARKERS):
            time.sleep(0.5)          # let the rest of the output arrive
            return read_log(log)
        if not alive():
            return read_log(log)
        time.sleep(0.25)
    return read_log(log)


# ---- QEMU ---------------------------------------------------------------

def qemu_cmd(image, serial_log, headless, extra=(), vars_name="ovmf-vars.fd"):
    """vars_name: the firmware's writable variable store in build/; machines that run at the same
    time each get their own."""
    qemu = find("qemu-system-x86_64", QEMU_DIRS)
    share = os.path.join(os.path.dirname(qemu), "share")
    code = os.path.join(share, "edk2-x86_64-code.fd")
    vars_template = os.path.join(share, "edk2-i386-vars.fd")   # the x86_64 firmware uses this vars layout
    vars_copy = os.path.join(BUILD, vars_name)
    if not os.path.isfile(vars_copy):
        shutil.copyfile(vars_template, vars_copy)
    cmd = [qemu, "-machine", "q35", "-m", "512", "-no-reboot",
           "-drive", f"if=pflash,format=raw,readonly=on,file={code}",
           "-drive", f"if=pflash,format=raw,file={vars_copy}",
           "-drive", f"format=raw,file={image},cache=unsafe",   # fast flushes; power cuts are simulated in the guest
           "-serial", f"file:{serial_log}", *extra]
    if headless:
        cmd += ["-display", "none"]
    return cmd


def qemu_boot(image, log, extra=(), vars_name="ovmf-vars.fd"):
    if os.path.isfile(log):
        os.remove(log)
    return subprocess.Popen(qemu_cmd(image, log, headless=True, extra=extra, vars_name=vars_name),
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def qemu_test(cmdline, extra=()):
    log = os.path.join(BUILD, "serial-qemu.log")
    proc = qemu_boot(image_for(cmdline), log, extra=extra)
    try:
        return wait_for_done(log, lambda: proc.poll() is None), log
    finally:
        if proc.poll() is None:
            proc.kill()            # our own QEMU process, by handle
        proc.wait()


def qemu_run(cmdline):
    log = os.path.join(BUILD, "serial-qemu.log")
    subprocess.Popen(qemu_cmd(image_for(cmdline), log, headless=False))
    print(f"QEMU started. Serial log: {os.path.relpath(log, ROOT)}")


def screenshot(out, cmdline):
    log = os.path.join(BUILD, "serial-shot.log")
    port = 45454
    proc = qemu_boot(image_for(cmdline), log, extra=["-monitor", f"tcp:127.0.0.1:{port},server,nowait"])
    try:
        wait_for_done(log, lambda: proc.poll() is None)
        time.sleep(1.0)
        with socket.create_connection(("127.0.0.1", port)) as s:
            time.sleep(0.3)
            s.sendall(f"screendump {os.path.abspath(out).replace(os.sep, '/')} -f png\n".encode())
            time.sleep(1.5)
    finally:
        if proc.poll() is None:
            proc.kill()
        proc.wait()
    print(f"OK: {out}" if os.path.isfile(out) else "ERROR: no screenshot written")


def monitor_port():
    # OPALINE_MONITOR_PORT lets several checkouts run their QEMU tests at the same time
    return int(os.environ.get("OPALINE_MONITOR_PORT", "45455"))


class QemuSession:
    """A headless QEMU with its monitor open: wait for serial output, type keys, take screenshots."""

    # characters the tests type -> QEMU key names (US layout)
    KEYS = {" ": "spc", "\n": "ret", "/": "slash", ".": "dot", "-": "minus", ">": "shift-dot",
            '"': "shift-apostrophe", "_": "shift-minus", ":": "shift-semicolon", "=": "equal",
            "$": "shift-4", "?": "shift-slash", "\t": "tab", "\b": "backspace",
            "(": "shift-9", ")": "shift-0", "'": "apostrophe", ",": "comma", "{": "shift-bracket_left",
            "}": "shift-bracket_right", "[": "bracket_left", "]": "bracket_right", "+": "shift-equal",
            "*": "shift-8", ";": "semicolon", "&": "shift-7", "|": "shift-backslash", "\\": "backslash"}

    def __init__(self, image, log_name="serial-session.log", port=None, vars_name="ovmf-vars.fd"):
        port = port or monitor_port()
        self.log = os.path.join(BUILD, log_name)
        self.port = port
        self.proc = qemu_boot(image, self.log, extra=["-monitor", f"tcp:127.0.0.1:{port},server,nowait"],
                              vars_name=vars_name)
        self.sock = None

    def text(self):
        return read_log(self.log)

    def wait_for(self, needle, timeout=60, start=0):
        """Waits until `needle` appears in the serial output after position `start`."""
        deadline = time.time() + timeout
        while time.time() < deadline:
            t = self.text()
            if needle in t[start:]:
                return True
            if self.proc.poll() is not None:
                return False
            time.sleep(0.2)
        return False

    def monitor(self, command):
        if not self.sock:
            self.sock = socket.create_connection(("127.0.0.1", self.port))
            time.sleep(0.3)
        self.sock.sendall((command + "\n").encode())

    def type(self, text):
        """Types text; "<name>" sends a special key by its QEMU name (<left>, <home>, <delete>...)."""
        i = 0
        while i < len(text):
            ch = text[i]
            if ch == "<" and ">" in text[i:]:
                end = text.index(">", i)
                key = text[i + 1:end]
                i = end + 1
            else:
                i += 1
                if ch.isalnum() and ch.isascii():
                    key = ("shift-" + ch.lower()) if ch.isupper() else ch
                else:
                    key = self.KEYS[ch]
            self.monitor(f"sendkey {key}")
            time.sleep(0.05)

    def key(self, name):
        """Sends one key by its QEMU name ("a", "shift-a", "ctrl_r", "kp_enter"...), like type() does."""
        self.monitor(f"sendkey {name}")
        time.sleep(0.05)

    def mouse_move(self, dx, dy, dz=0):
        """Moves the mouse by (dx, dy), dy positive = down; dz is the wheel (positive = up)."""
        self.monitor(f"mouse_move {dx} {dy} {dz}" if dz else f"mouse_move {dx} {dy}")
        time.sleep(0.05)

    def mouse_button(self, mask):
        """Sets the pressed buttons (bit 0 = left, 1 = right, 2 = middle); 0 releases all."""
        self.monitor(f"mouse_button {mask}")
        time.sleep(0.05)

    def screenshot(self, out):
        self.monitor(f"screendump {os.path.abspath(out).replace(os.sep, '/')} -f png")
        time.sleep(1.5)

    def pixels(self):
        """The screen as (width, height, RGB bytes), through a PPM screendump (no image library needed)."""
        path = os.path.join(BUILD, "screen.ppm")
        if os.path.isfile(path):
            os.remove(path)
        self.monitor(f"screendump {os.path.abspath(path).replace(os.sep, '/')}")
        for _ in range(50):
            time.sleep(0.1)
            if os.path.isfile(path) and os.path.getsize(path) > 100:
                break
        time.sleep(0.3)
        with open(path, "rb") as f:
            data = f.read()
        os.remove(path)
        parts = data.split(b"\n", 3)          # "P6", "W H", "255", pixels
        w, h = map(int, parts[1].split())
        return w, h, parts[3]

    def close(self):
        if self.sock:
            self.sock.close()
        if self.proc.poll() is None:
            self.proc.kill()
        self.proc.wait()


# console geometry (kernel/console.c, assets/fonts/console.fnt)
CONSOLE_MARGIN, CELL_W, CELL_H = 16, 9, 18


def same_cells(screen, row_a, row_b, cells, cursor=None):
    """True if the first `cells` character cells of two console rows have identical pixels.
    Cell `cursor` of row_a may also be the inverse of row_b's (the blinking block cursor is drawn
    by inverting its cell: kernel/console.c)."""
    w, _, px = screen
    for dy in range(CELL_H):
        ya, yb = CONSOLE_MARGIN + row_a * CELL_H + dy, CONSOLE_MARGIN + row_b * CELL_H + dy
        xa = (ya * w + CONSOLE_MARGIN) * 3
        xb = (yb * w + CONSOLE_MARGIN) * 3
        if cursor is None:
            if px[xa:xa + cells * CELL_W * 3] != px[xb:xb + cells * CELL_W * 3]:
                return False
            continue
        c0, c1 = cursor * CELL_W * 3, (cursor + 1) * CELL_W * 3
        if px[xa:xa + c0] != px[xb:xb + c0] or px[xa + c1:xa + cells * CELL_W * 3] != px[xb + c1:xb + cells * CELL_W * 3]:
            return False
        a, b = px[xa + c0:xa + c1], px[xb + c0:xb + c1]
        if a != b and a != bytes(255 - v for v in b):
            return False
    return True


def shell_test():
    """Types commands into the shell and checks what it prints (on a fresh disk, so earlier runs
    cannot change the result)."""
    path = os.path.join(BUILD, "shell.img")
    build.make_image(path)
    s = QemuSession(path)
    try:
        if not s.wait_for("opaline:/home$ ", timeout=QEMU_TIMEOUT):
            return False, s.text(), ["the shell prompt never appeared"]
        problems = []
        for keys, expect in [("echo ola mundo > nota.txt\n", "opaline:/home$ "), ("cat nota.txt\n", "ola mundo")]:
            mark = len(s.text())
            s.type(keys)
            if not s.wait_for(expect, timeout=30, start=mark) or not s.wait_for("$ ", timeout=10, start=mark):
                return False, s.text(), [f"after typing {keys.strip()!r}: {expect!r} not printed"]

        # Line editing: each sequence below must leave the line looking exactly like "cat nota.txt"
        # typed plainly (compared pixel by pixel with the same command two lines up: the screen
        # has scrolled, so the line being edited is the last one) and must then run that command.
        # Every sequence ends with the cursor at the end of the line; the cells after it (4 more)
        # are compared too, so text left over from a longer line shows, and the cursor's cell may
        # be inverted.
        edits = [
            ("Tab then Backspace in the middle of a word", "cat no\t\bta.txt"),
            ("Left arrows then Backspace", "cat notaa.txt<left><left><left><left>\b<end>"),
            ("Home then typing at the start", "at nota.txt<home>c<end>"),
            ("Left then Delete", "cat nota.txtZ<left><delete>"),
            ("Up arrow (history)", "<up>"),
            ("Tab in the middle, Left, Right and Delete", "cat nota<left><left>\t<left><right><left><delete><end>.txt"),
        ]
        typed = len("opaline:/home$ cat nota.txt")
        for what, keys in edits:
            s.type(keys)
            time.sleep(0.8)
            screen = s.pixels()
            rows = (screen[1] - 2 * CONSOLE_MARGIN) // CELL_H
            if not same_cells(screen, rows - 1, rows - 3, typed + 5, cursor=typed):
                problems.append(f"{what}: the edited line differs on screen from \"cat nota.txt\"")
            mark = len(s.text())
            s.type("\n")
            if not s.wait_for("ola mundo", timeout=30, start=mark) or not s.wait_for("$ ", timeout=10, start=mark):
                problems.append(f"{what}: the edited line did not run \"cat nota.txt\"")

        steps = [
            # Ctrl+C at the prompt throws the line away and gives a fresh prompt (the line must
            # not run: the next command shows only its own output)
            ("echo nao<ctrl-c>", "^C\r\nopaline:/home$ "),
            ("echo sim\n", "\r\nsim\r\n"),
            ("mkdir pasta\n", "opaline:/home$ "),
            ("ln -s nota.txt link.txt\n", "opaline:/home$ "),
            ("ls -l\n", "link.txt -> nota.txt"),
            ("cat link.txt\n", "ola mundo"),
            ("ls -l\n", "pasta/"),
            ("hello\n", "Hello from user space (3/3)"),
            ("crashnull\n", "[crashnull was stopped by signal 11]"),
            ("cd /apps\n", "opaline:/apps$ "),
            ("ls\n", "fstest"),
            ("cat /home/Documentos/nada\n", "ENOENT"),
            ("nosuchcmd\n", "nosuchcmd: command not found"),
            # job control: the program sleeps 300 s, so only the keys can bring the prompt back in time
            ("posixtest sleep\n", "sleeping..."),
            ("<ctrl-c>", "opaline:/apps$ "),
            ("posixtest sleep\n", "sleeping..."),
            ("<ctrl-z>", "[posixtest stopped; type fg to continue it]"),
            ("fg\n", "posixtest"),
            ("<ctrl-c>", "opaline:/apps$ "),
            # SE3: the environment reaches programs through fork + execve
            ("export GREETING=ola\n", "opaline:/apps$ "),
            ("posixtest env GREETING\n", "env GREETING=ola"),
            ("echo $GREETING $?\n", "ola 0"),
            ("FOO=bar posixtest env FOO\n", "env FOO=bar"),
            ("posixtest env FOO\n", "env FOO unset"),
            # raw mode: each key reaches the program at once, with no Enter
            ("posixtest rawkeys\n", "press keys, q quits"),
            ("a", "key 97"),
            ("b", "key 98"),
            ("<esc>", "key 27"),
            ("q", "rawkeys done"),
            # VMIN=3 VTIME=5: three keys typed quickly come back from one read()
            ("posixtest vmin\n", "type keys, q quits"),
            ("abc", "vmin got 3 bytes"),
            ("q", "vmin done"),
            # what was typed before tcsetattr(TCSAFLUSH) into raw mode is thrown away
            ("posixtest flushraw\n", "flushraw: type now"),
            ("xyz", "flushraw got 0 bytes"),
            # a program that leaves the terminal raw: the shell puts it back
            ("posixtest rawkeys\n", "press keys, q quits"),
            ("x", "rawkeys: leaving raw"),
            ("echo $GREETING-back\n", "ola-back"),
        ]
        for keys, expect in steps:
            mark = len(s.text())
            s.type(keys)
            if not s.wait_for(expect, timeout=30, start=mark):
                problems.append(f"after typing {keys.strip()!r}: {expect!r} not printed")
                break
        s.wait_for("opaline:/apps$ ", timeout=10, start=len(s.text()) - 200)
        s.screenshot(os.path.join(BUILD, "shell.png"))

        # posixtest typed in the shell, as a user runs it: found in $PATH (argv[0] is only its name),
        # not a session leader; every check it runs there must pass (about 45 s in QEMU)
        if not problems:
            mark = len(s.text())
            s.type("cd /home\n")
            s.wait_for("opaline:/home$ ", timeout=10, start=mark)
            mark = len(s.text())
            s.type("posixtest\n")
            if not s.wait_for("posixtest: ", timeout=300, start=mark):
                problems.append("posixtest typed in the shell did not finish in 300 s")
            else:
                s.wait_for("opaline:/home$ ", timeout=20, start=mark)
                out = s.text()[mark:]
                fails = [line.strip() for line in out.splitlines() if line.strip().startswith("FAIL ")]
                if fails or "POSIXTEST_OK posixtest" not in out:
                    problems.append("posixtest typed in the shell: " + ("; ".join(fails[:5]) or "no POSIXTEST_OK"))

        # leaving the main shell turns the computer off (ACPI): QEMU must exit by itself
        s.type("exit\n")
        deadline = time.time() + 20
        while s.proc.poll() is None and time.time() < deadline:
            time.sleep(0.2)
        if "Shutting down..." not in s.text():
            problems.append("\"exit\" did not print \"Shutting down...\"")
        if s.proc.poll() is None:
            problems.append("\"exit\" did not power the machine off (QEMU still running)")
        return not problems, s.text(), problems
    finally:
        s.close()
        os.remove(path)


def persistence_test():
    """Boots the same disk twice: the second boot must see what the first wrote (/apps/fstest,
    one of the SELFTEST boot self-tests, counts the boots in /home/persist.txt). The disk is
    also read on the host (tools/efs3.py) and checked for consistency after each boot."""
    import efs3
    path = os.path.join(BUILD, "persist.img")
    build.make_image(path, SELFTEST)   # a fresh disk
    problems, log = [], ""
    for boot, expect in ((1, "persist: first boot of this disk"), (2, "persist: found from a previous boot (boot 1)")):
        s = QemuSession(path, log_name="serial-persist.log")
        try:
            ok = s.wait_for(BOOT_OK, timeout=QEMU_TIMEOUT)
            log = s.text()
        finally:
            s.close()
        if not ok or expect not in log:
            problems.append(f"boot {boot}: {expect!r} not printed")
            break
        fs = efs3.Efs3.from_disk(path, replay=False)   # after a clean run the journal must be empty
        counter = fs.read(fs.lookup("/home/persist.txt")).decode()
        if counter != f"{boot}\n":
            problems.append(f"boot {boot}: /home/persist.txt read on the host is {counter!r}, expected {boot!r}")
        errors = fs.check()
        problems += [f"boot {boot}: fsck: {e}" for e in errors[:5]]
    os.remove(path)
    return not problems, log, problems


def powercut_test():
    """Stage SE2: the disk loses power in the middle of a file system workload (the kernel drops every
    block write after the N-th: "test=powercut:N"); the next normal boot must repair it from the EFS3
    journal, and the host's fsck must then find nothing wrong. N runs over the whole workload.
    Both boots also run the SELFTEST boot self-tests, so /apps/fstest works on the repaired disk."""
    import re
    import efs3
    path = os.path.join(BUILD, "powercut.img")
    log = os.path.join(BUILD, "serial-powercut.log")
    problems, texts = [], []

    def boot(img):
        proc = qemu_boot(img, log)
        try:
            return wait_for_done(log, lambda: proc.poll() is None)
        finally:
            if proc.poll() is None:
                proc.kill()
            proc.wait()

    def cut_and_repair(n):
        cmd = f"test=powercut:{n}"
        build.make_image(path, f"{SELFTEST} {cmd}")
        text1 = boot(path)
        texts.append(text1)
        if POWERCUT_OK not in text1:
            return False, [f"cut after {n} writes: the workload did not reach its end"], text1
        with open(path, "r+b") as f:   # the second boot has no power cut: blank out that word
            data = f.read()
            at = data.find(cmd.encode())
            if at < 0:
                return False, [f"cut after {n} writes: the command line is not in the image"], text1
            f.seek(at)
            f.write(b" " * len(cmd))
        text2 = boot(path)
        texts.append(text2)
        if BOOT_OK not in text2:
            return False, [f"cut after {n} writes: the next boot did not complete"], text2
        errors = efs3.Efs3.from_disk(path, replay=False).check()
        return "journal replayed" in text2, [f"cut after {n} writes: fsck: {e}" for e in errors[:4]], text2

    # first the whole workload, to learn how many writes it makes
    build.make_image(path, f"{SELFTEST} test=powercut:0")
    text = boot(path)
    m = re.search(r"POWERCUT workload finished: (\d+) writes", text)
    if not m:
        os.remove(path)
        return False, text, ["the power-cut workload did not finish"]
    total = int(m.group(1))
    points = sorted({1, 2, *(total * k // 8 for k in range(1, 8)), total - 1})
    replays = 0
    for n in points:
        replayed, errors, text = cut_and_repair(n)
        replays += replayed
        problems += errors
    if not problems and not replays:
        problems.append("no power cut needed the journal: the test did not exercise it")
    os.remove(path)
    summary = f"[vm.py: {total} writes in the workload; cut after {points}; journal replayed {replays} times]"
    return not problems, "\n".join(texts) + "\n" + summary + "\n", problems + ([] if problems else [])


def python_test():
    """Stage E7.1: runs CPython from the shell (on a fresh disk): the version line, the smoke script
    tests/python/smoke.py (installed as /system/tests/python/smoke.py) and the exit status; since
    E7.4 the smoke script runs with both python3 (dynamic) and python3-static. No
    expected string occurs in the line typed for it, so the shell's echo cannot satisfy a check."""
    path = os.path.join(BUILD, "python.img")
    build.make_image(path)
    s = QemuSession(path, log_name="serial-python.log")
    try:
        if not s.wait_for("opaline:/home$ ", timeout=QEMU_TIMEOUT):
            return False, s.text(), ["the shell prompt never appeared"]
        problems = []
        steps = [
            ('python3 -c "import sys; print(sys.version_info[:3], sys.prefix)"\n', "(3, 14, 7) /system", 120),
            ("python3 /system/tests/python/smoke.py dynamic\n", "PYTHON_SMOKE_OK", 600),
            # stage E7.4: the same checks with the fallback interpreter (every module built in)
            ('python3-static -c "import sys; print(sys.version_info[:3], sys.prefix)"\n', "(3, 14, 7) /system", 120),
            ("python3-static /system/tests/python/smoke.py static\n", "PYTHON_SMOKE_OK", 600),
            # the shell has no ";": the exit status is read by the next line
            ('python3 -c "raise SystemExit(40+2)"\n', "opaline:/home$ ", 120),
            ('echo "rc=$?"\n', "rc=42", 30),
        ]
        for keys, expect, timeout in steps:
            mark = len(s.text())
            s.type(keys)
            # the next prompt ends the step (the one before `mark` was printed before typing)
            if not s.wait_for("opaline:/home$ ", timeout=timeout, start=mark):
                problems.append(f"after typing {keys.strip()!r}: the prompt did not come back")
                break
            if expect not in s.text()[mark:]:
                problems.append(f"after typing {keys.strip()!r}: {expect!r} not printed")
        return not problems, s.text(), problems
    finally:
        s.close()
        os.remove(path)


def repl_test():
    """Stage E7.2: the interactive Python REPL (_pyrepl, TERM=linux) on the console: expressions,
    non-ASCII text, a multi-line block, a traceback, line editing and history, Ctrl+C in a loop,
    exit() back to the shell. No expected string occurs in the keys typed for it, so the echo of
    the typed line cannot satisfy a check. Saves a screenshot of the session as build/repl.png."""
    path = os.path.join(BUILD, "repl.img")
    build.make_image(path)
    s = QemuSession(path, log_name="serial-repl.log")
    try:
        if not s.wait_for("opaline:/home$ ", timeout=QEMU_TIMEOUT):
            return False, s.text(), ["the shell prompt never appeared"]
        problems = []
        steps = [   # keys, expected output, timeout, then the prompt that must follow
            ("python3\n", "Python 3.14.7", 120, ">>> "),
            ("6*7\n", "42", 30, ">>> "),
            ('x = "a\\u00e7\\u00e3o"\n', None, 30, ">>> "),
            ("len(x), x.upper()\n", "(4, 'AÇÃO')", 30, ">>> "),
            ("def f(n):\n", None, 30, "... "),
            ("    return n*n\n\n", None, 30, ">>> "),
            ("f(12)\n", "144", 30, ">>> "),
            ("1/0\n", "ZeroDivisionError", 30, ">>> "),
            # line editing: Home, Right x7 and an insertion make print(1+2) print(10+2)
            ("print(1+2)<home>" + "<right>" * 7 + "0\n", "12", 30, ">>> "),
            # history: Up brings back print(10+2), Left and an insertion make it print(10+20)
            ("<up><left>0\n", "30", 30, ">>> "),
            ("while True: pass\n\n", None, 0, None),
            ("<ctrl-c>", "KeyboardInterrupt", 30, ">>> "),
            ("7+8\n", "15", 30, ">>> "),
        ]
        for keys, expect, timeout, prompt in steps:
            mark = len(s.text())
            s.type(keys)
            if expect is None and prompt is None:
                time.sleep(2)   # the loop runs
                continue
            if expect and not s.wait_for(expect, timeout=timeout, start=mark):
                problems.append(f"after typing {keys!r}: {expect!r} not printed")
                break
            if prompt and not s.wait_for(prompt, timeout=timeout, start=mark):
                problems.append(f"after typing {keys!r}: the prompt {prompt!r} did not come")
                break
        if not problems:
            time.sleep(1)
            s.screenshot(os.path.join(BUILD, "repl.png"))
            # the screen, not only COM1: the prompt is drawn in bold magenta (ESC [ 1 ; 35 m), which only
            # the console's escape sequence support turns into that color instead of visible text
            _, _, rgb = s.pixels()
            if bytes([0xDD, 0xB3, 0xF5]) not in rgb:
                problems.append("no bold magenta prompt on screen: escape sequences were not interpreted")
            mark = len(s.text())
            s.type("exit()\n")
            if not s.wait_for("opaline:/home$ ", timeout=60, start=mark):
                problems.append("exit() did not bring the shell prompt back")
            else:
                mark = len(s.text())
                s.type('echo "back=$?"\n')
                if not s.wait_for("back=0", timeout=30, start=mark):
                    problems.append("the shell did not run a command after the REPL")
        return not problems, s.text(), problems
    finally:
        s.close()
        os.remove(path)


CPYTHON_MIN_TIMEOUT = 600        # seconds; a module's limit is max(this, 4 x its estimate)
CPYTHON_SESSIONS = int(os.environ.get("OPALINE_CPYTHON_VMS", "3"))   # virtual machines at once


def cpython_plan(modules, n):
    """Spreads (module, seconds) over n machines, longest first onto the least loaded machine.
    Returns up to n lists of (module, seconds), each in the order its machine runs them."""
    plans = [[0, []] for _ in range(n)]
    for mod, secs in sorted(modules, key=lambda m: -m[1]):
        plan = min(plans, key=lambda p: p[0])
        plan[0] += secs
        plan[1].append((mod, secs))
    return [p[1] for p in plans if p[1]]


def cpython_session(i, image, mods, ignores, rows, problems, texts):
    """One machine of cpython_test: boots `image`, writes the ignore file, then runs its modules
    one `python3 -m test` at a time. Appends a row per module to `rows` (and what went wrong to
    `problems`); its serial output ends up in texts[i]."""
    s = QemuSession(image, log_name=f"serial-cpython-{i}.log", port=monitor_port() + i,
                    vars_name=f"ovmf-vars-cpython-{i}.fd")
    try:
        if not s.wait_for("opaline:/home$ ", timeout=600):   # generous: several machines boot at once
            problems.append(f"vm{i}: the shell prompt never appeared")
            return
        mark = len(s.text())
        s.type("python3 /system/tests/python/cpython_tests.py ignorefile /tmp/cpython-ignore.txt\n")
        if not s.wait_for("opaline:/home$ ", timeout=120, start=mark) or \
                f"{len(ignores)} ignore patterns written" not in s.text()[mark:]:
            problems.append(f"vm{i}: cpython_tests.py did not write the ignore file")
            return
        for k, (mod, secs) in enumerate(mods):
            # regrtest's --timeout bounds the whole module (one regrtest "test"), so it scales with
            # the estimate; the host waits a little longer, for the traceback regrtest prints
            limit = max(CPYTHON_MIN_TIMEOUT, 4 * secs)
            t0 = time.time()
            mark = len(s.text())
            s.type(f"python3 -m test -W --timeout {limit} --ignorefile /tmp/cpython-ignore.txt {mod}\n")
            done = s.wait_for("opaline:/home$ ", timeout=limit + 300, start=mark)
            out = re.sub(r"\x1b\[[0-9;]*m", "", s.text()[mark:])
            result = re.findall(r"^Result: (.*?)\s*$", out, re.M)
            totals = re.findall(r"^Total tests: (.*?)\s*$", out, re.M)
            counts = dict(kv.split("=") for kv in (totals[-1].split() if totals else []) if "=" in kv)
            n_ign = sum(1 for p, _ in ignores if p.startswith(f"test.{mod}."))
            rows.append((mod, i, counts.get("run", "?"), counts.get("skipped", "0"), n_ign,
                         result[-1] if result else "-", time.time() - t0))
            if not done:
                problems.append(f"{mod}: the prompt did not come back in {limit + 300} s; "
                                f"not run: {[m for m, _ in mods[k + 1:]]}")
                return
            if not result or result[-1] != "SUCCESS":
                bad = [l.strip() for l in out.splitlines() if re.match(r"(FAIL|ERROR): |Timeout \(", l)]
                problems.append(f"{mod}: {result[-1] if result else 'no Result line'} {bad[:6]}")
    except Exception as e:                       # a broken machine must not hide the others' results
        problems.append(f"vm{i}: {type(e).__name__}: {e}")
    finally:
        texts[i] = s.text()
        s.close()


def cpython_test(only=None, sessions=CPYTHON_SESSIONS):
    """Stage E7.5: a subset of CPython's own regression tests (tests/python/cpython_tests.txt: the
    modules, and the tests ignored with their reasons). `sessions` machines run at the same time,
    each from its own copy of the image, firmware variables, serial log and monitor port
    (OPALINE_MONITOR_PORT + i), with the modules spread over them by their estimated seconds
    (cpython_plan). On each fresh disk the installed cpython_tests.py writes the plain ignore file
    regrtest reads, then each module runs in its own `python3 -m test` (one hang cannot take the
    others down; --timeout ends a hung module). Passes only if every module ends with
    "Result: SUCCESS". Prints a per-module table and the wall-clock time. `only`: module names to
    run instead of the whole list. The typed lines never contain "Result:", so the shell's echo
    cannot satisfy a check."""
    import threading
    sys.path.insert(0, os.path.join(ROOT, "tests", "python"))
    import cpython_tests
    modules, ignores, dropped = cpython_tests.parse()
    if only:
        modules = [m for m in modules if m[0] in only]
    plans = cpython_plan(modules, sessions)
    images = [os.path.join(BUILD, f"cpython-test-{i}.img") for i in range(len(plans))]
    rows, problems, texts = [], [], [""] * len(plans)
    start = time.time()
    try:
        build.make_image(images[0])
        for img in images[1:]:
            shutil.copyfile(images[0], img)          # never two machines on one disk
        threads = [threading.Thread(target=cpython_session,
                                    args=(i, images[i], plans[i], ignores, rows, problems, texts))
                   for i in range(len(plans))]
        for t in threads:
            t.start()
        for t in threads:
            t.join()
    finally:
        for img in images:
            if os.path.isfile(img):
                os.remove(img)
    wall = time.time() - start
    order = [m for m, _ in modules]
    rows.sort(key=lambda r: order.index(r[0]))
    missing = [m for m in order if m not in {r[0] for r in rows}]
    if missing and not problems:
        problems.append(f"modules with no result: {missing}")
    print(f"    {'module':42} {'vm':>2} {'run':>5} {'skip':>5} {'ign*':>5}  result        time")
    for mod, vm, run, skip, ign, res, secs in rows:
        print(f"    {mod:42} {vm:>2} {run:>5} {skip:>5} {ign:>5}  {res:12} {secs:6.0f} s")
    busy = [sum(r[6] for r in rows if r[1] == i) for i in range(len(plans))]
    print(f"    ign* = ignore patterns (tests or whole classes); {len(ignores)} patterns, "
          f"{len(dropped)} modules dropped; {len(plans)} machines busy "
          f"{', '.join(f'{b:.0f}' for b in busy)} s; wall clock {wall:.0f} s", flush=True)
    return not problems, "\n".join(f"==== vm{i} ====\n{t}" for i, t in enumerate(texts)), problems


def line_end(text, want, start=0):
    """The position just past the first line at or after `start` that is exactly `want` (a trailing
    \\r is ignored), or -1: `value=1` must not match `value=10`."""
    m = re.compile(rf"^{re.escape(want)}\r?$", re.M).search(text, start)
    return m.end() if m else -1


def input_test():
    """Stage E8.1: the evdev devices /dev/input/event0 (keyboard) and event1 (mouse). Runs
    /apps/inputtest in the shell, then sends one key or mouse action at a time through the QEMU
    monitor and waits for the events it must print before the next action. The table below is the
    one place with the expectations (event lines are "event <N> type=<t> code=<c> value=<v>"; type
    1 = EV_KEY, 2 = EV_REL); each expected line must match a whole serial-log line."""
    ev = lambda n, t, c, v: f"event {n} type={t} code={c} value={v}"
    key = lambda code: [ev(0, 1, code, 1), ev(0, 1, code, 0)]       # every key: press, then release
    # (what, actions, expected): an expected entry is a string that must appear, in this order,
    # after the previous one (whole lines); ("sum", code, total) = the REL values of that code on event1 add up to total
    table = [
        ("plain key", [("key", "a")], key(30)),                                     # KEY_A
        ("shift first", [("key", "shift-a")], [ev(0, 1, 42, 1), ev(0, 1, 30, 1)]),  # KEY_LEFTSHIFT before KEY_A
        ("right ctrl", [("key", "ctrl_r")], key(97)),                               # KEY_RIGHTCTRL (E0 1D)
        ("AltGr", [("key", "alt_r")], key(100)),                                    # KEY_RIGHTALT (E0 38)
        ("left meta", [("key", "meta_l")], key(125)),                               # KEY_LEFTMETA (E0 5B)
        ("ABNT2 slash", [("key", "ro")], key(89)),                                  # KEY_RO, set-1 scan code 0x73
        ("ABNT2 keypad dot", [("key", "kp_comma")], key(121)),                      # KEY_KPCOMMA, scan code 0x7E
        ("cursor up", [("key", "up")], key(103)),                                   # KEY_UP (E0 48)
        ("delete", [("key", "delete")], key(111)),                                  # KEY_DELETE (E0 53)
        ("keypad enter", [("key", "kp_enter")], key(96)),                           # KEY_KPENTER (E0 1C)
        ("F1", [("key", "f1")], key(59)),                                           # KEY_F1
        # QEMU: dy positive = down = REL_Y positive
        ("mouse move", [("move", 10, -5, 0)], [("sum", 0, 10), ("sum", 1, -5)]),    # REL_X = 0, REL_Y = 1
        ("left button", [("button", 1), ("button", 0)],                             # BTN_LEFT = 272
         [ev(1, 1, 272, 1), ev(1, 1, 272, 0)]),
        # QEMU button masks: 1 = left, 2 = right, 4 = middle
        ("right button", [("button", 2), ("button", 0)],                            # BTN_RIGHT = 273
         [ev(1, 1, 273, 1), ev(1, 1, 273, 0)]),
        ("middle button", [("button", 4), ("button", 0)],                           # BTN_MIDDLE = 274
         [ev(1, 1, 274, 1), ev(1, 1, 274, 0)]),
        # QEMU: dz > 0 = wheel up = REL_WHEEL (code 8) +1
        ("wheel up", [("move", 0, 0, 1)], [ev(1, 2, 8, 1)]),
        ("escape ends the program", [("key", "esc")], ["inputtest: tty quiet during the grab", "INPUTTEST_DONE"]),
    ]
    path = os.path.join(BUILD, "input.img")
    build.make_image(path)
    s = QemuSession(path, log_name="serial-input.log")
    try:
        if not s.wait_for("opaline:/home$ ", timeout=QEMU_TIMEOUT):
            return False, s.text(), ["the shell prompt never appeared"]
        problems = []
        mark = len(s.text())
        s.type("inputtest\n")
        if not s.wait_for("inputtest: ready", timeout=60, start=mark):
            seen = [l for l in s.text()[mark:].splitlines() if "inputtest: cannot open" in l]
            problems.append(f"\"inputtest: ready\" not printed ({seen[0].strip() if seen else 'no inputtest output'})")
            return False, s.text(), problems
        head = s.text()[mark:]
        for dev in ("/dev/input/event0", "/dev/input/event1"):
            if not re.search(rf'inputtest: {dev} name="', head):
                problems.append(f"no identity line with name=\" for {dev}")
        if "inputtest: unprivileged open: EACCES" not in head:
            problems.append("the unprivileged open of event0 did not fail with EACCES")

        def rel_sum(since, code):
            return sum(int(m.group(1)) for m in
                       re.finditer(rf"^event 1 type=2 code={code} value=(-?\d+)\r?$", s.text()[since:], re.M))

        for what, actions, expected in table:
            mark = len(s.text())
            for action in actions:
                {"key": s.key, "move": s.mouse_move, "button": s.mouse_button}[action[0]](*action[1:])
            pos, failed = mark, None
            for want in expected:
                if isinstance(want, tuple):
                    _, code, total = want
                    deadline = time.time() + 10
                    while rel_sum(mark, code) != total and time.time() < deadline:
                        time.sleep(0.2)
                    if rel_sum(mark, code) == total:
                        time.sleep(0.5)   # a late extra event would show as a different sum
                    if rel_sum(mark, code) != total:
                        failed = f"REL code {code} sums to {rel_sum(mark, code)}, expected {total}"
                        break
                    continue
                deadline = time.time() + 10
                while line_end(s.text(), want, pos) < 0 and time.time() < deadline and s.proc.poll() is None:
                    time.sleep(0.2)
                found = line_end(s.text(), want, pos)
                if found < 0:
                    failed = f"{want!r} not printed"
                    break
                pos = found
            if failed:
                problems.append(f"{what}: {failed}")
                break
        else:
            # the program restored the terminal and flushed the keys: the prompt comes back, then "exit"
            if not s.wait_for("opaline:/home$ ", timeout=20, start=pos):
                problems.append("the shell prompt did not come back after INPUTTEST_DONE")
        if not problems:
            s.type("exit\n")
            deadline = time.time() + 20
            while s.proc.poll() is None and time.time() < deadline:
                time.sleep(0.2)
            if s.proc.poll() is None:
                problems.append("\"exit\" did not power the machine off (QEMU still running)")
        return not problems, s.text(), problems
    finally:
        s.close()
        os.remove(path)


# ---- keyboard layouts (E8.2) ---------------------------------------------

# What each layout must make of the keys. A key is a QEMU key name, "shift-" or "alt_r-" in front
# for a modifier; the same list is typed through the QEMU monitor (sendkey) and, as set-1 scan
# codes, through VirtualBox (keyboardputscancode). The text is what /apps/kbdtest must report for the
# line (as UTF-8 bytes). The dead keys (a key that waits for the next one) are in the US-International
# and ABNT2 rows; "ação, über, ñ" is the stage's criterion. US has no way to type those letters, so
# its rows check that the dead-key keys of the other layouts are plain characters there.
LAYOUT_CASES = {
    "abnt2": [
        ("ação, über, ñ", "a semicolon apostrophe a o comma spc shift-6 u b e r comma spc apostrophe n",
         "ação, über, ñ"),
        ("the quote key, the ABNT2 keys and AltGr", "grave_accent shift-grave_accent ro shift-ro alt_r-ro",
         "'\"/?°"),
        ("dead keys then space give the accent", "bracket_left spc shift-bracket_left spc apostrophe spc "
         "shift-apostrophe spc shift-6 spc", "´`~^¨"),
        ("a dead key then a letter it cannot accent", "bracket_left x", "´x"),
        ("acute and c make ç, the capital with Shift", "bracket_left c bracket_left shift-c", "çÇ"),
        ("Backspace erases a whole ç", "a semicolon backspace b", "ab"),
        ("Backspace drops a waiting dead key", "apostrophe backspace a", "a"),
    ],
    "us-intl": [
        ("ação, über, ñ", "a apostrophe c shift-grave_accent a o comma spc shift-apostrophe u b e r comma spc "
         "shift-grave_accent n", "ação, über, ñ"),
        ("AltGr: ç, ñ and the apostrophe", "alt_r-comma alt_r-n alt_r-apostrophe", "çñ'"),
        ("dead keys then space give the character itself", "apostrophe spc shift-apostrophe spc grave_accent spc "
         "shift-grave_accent spc shift-6 spc", "'\"`~^"),
        ("a dead key then a letter it cannot accent, and twice", "apostrophe x apostrophe apostrophe", "'x'"),
        ("accented capitals", "apostrophe shift-e shift-6 shift-e", "ÉÊ"),
    ],
    "us": [
        ("the dead-key keys are plain characters", "a apostrophe c shift-grave_accent shift-6 shift-apostrophe "
         "grave_accent", "a'c~^\"`"),
        ("AltGr gives nothing", "x alt_r-e y", "xy"),
    ],
}
# the order the layouts run in: ABNT2 first, from `keymap=abnt2` on the command line
LAYOUT_ORDER = ["abnt2", "us-intl", "us"]


def kbdtest_line(text):
    data = text.encode("utf-8")
    return f"kbdtest: {len(data)} bytes: " + " ".join(f"{b:02x}" for b in data)


def last_text_row(screen):
    """The last console row with anything on it (the line being edited, on a screen that has not
    scrolled yet)."""
    w, h, px = screen
    bg = px[:3]
    for row in range((h - 2 * CONSOLE_MARGIN) // CELL_H - 1, -1, -1):
        for dy in range(CELL_H):
            y = CONSOLE_MARGIN + row * CELL_H + dy
            line = px[(y * w + CONSOLE_MARGIN) * 3:(y * w + w - CONSOLE_MARGIN) * 3]
            if any(line[i:i + 3] != bg for i in range(0, len(line), 3)):
                return row
    return 0


def layouts_test():
    """Stage E8.2: the keyboard layouts of the text terminal. Boots with `keymap=abnt2`, then
    (1) edits a line holding ç in the shell (insert, Backspace and Delete in the middle of a line, and
    arrows over a character of two bytes) and compares the screen with the same line typed plainly;
    (2) types each case of LAYOUT_CASES into /apps/kbdtest, which prints the bytes it received,
    switching with /apps/loadkeys between layouts."""
    path = os.path.join(BUILD, "layouts.img")
    build.make_image(path, "keymap=abnt2")
    s = QemuSession(path, log_name="serial-layouts.log")
    try:
        if not s.wait_for("opaline:/home$ ", timeout=QEMU_TIMEOUT):
            return False, s.text(), ["the shell prompt never appeared"]
        problems = []
        if "Keyboard layout: abnt2" not in s.text():
            problems.append("keymap=abnt2 on the command line did not select ABNT2")

        # (1) line editing with a two-byte character; ç is the ABNT2 key where US has `;`
        mark = len(s.text())
        s.type("echo a<semicolon>b\n")
        if not s.wait_for("\r\naçb\r\n", timeout=30, start=mark):
            return False, s.text(), problems + ["typing ç in the shell: \"açb\" not printed by echo"]
        s.wait_for("opaline:/home$ ", timeout=10, start=mark)
        typed = len("opaline:/home$ echo açb")
        edits = [
            ("a character inserted in the middle of a line", "echo ab<left><semicolon><end>"),
            ("Backspace erases a whole ç", "echo a<semicolon><semicolon>b<left>\b<end>"),
            ("Delete erases a whole ç", "echo a<semicolon><semicolon>b<left><left><delete><end>"),
            ("Left and Right over a ç", "echo a<semicolon>b<left><left><right><right><end>"),
        ]
        for what, keys in edits:
            s.type(keys)
            time.sleep(0.8)
            screen = s.pixels()
            row = last_text_row(screen)
            if not same_cells(screen, row, row - 2, typed + 5, cursor=typed):
                problems.append(f"{what}: the edited line differs on screen from \"echo açb\"")
            mark = len(s.text())
            s.type("\n")
            if not s.wait_for("\r\naçb\r\n", timeout=30, start=mark):
                problems.append(f"{what}: the edited line did not run \"echo açb\"")
            s.wait_for("opaline:/home$ ", timeout=10, start=mark)

        # (2) what a program receives, per layout
        for i, layout in enumerate(LAYOUT_ORDER):
            mark = len(s.text())
            s.type("loadkeys\n" if i == 0 else f"loadkeys {layout}\n")
            want = f"current: {layout}" if i == 0 else f"loadkeys: {layout}"
            if not s.wait_for(want, timeout=30, start=mark):
                problems.append(f"loadkeys: {want!r} not printed")
                break
            s.wait_for("opaline:/home$ ", timeout=10, start=mark)
            mark = len(s.text())
            s.type("kbdtest\n")
            if not s.wait_for("kbdtest: ready", timeout=30, start=mark):
                problems.append(f"{layout}: kbdtest did not start")
                break
            for what, keys, text in LAYOUT_CASES[layout]:
                mark = len(s.text())
                for key in keys.split():
                    s.key(key)
                s.key("ret")
                want = kbdtest_line(text)
                deadline = time.time() + 10
                while line_end(s.text(), want, mark) < 0 and time.time() < deadline and s.proc.poll() is None:
                    time.sleep(0.2)
                if line_end(s.text(), want, mark) < 0:
                    got = re.search(r"^kbdtest: \d+ bytes:.*$", s.text()[mark:], re.M)
                    problems.append(f"{layout}, {what}: {want!r} not printed"
                                    + (f" (got {got.group(0)!r})" if got else ""))
            mark = len(s.text())
            s.type("q\n")
            s.wait_for("kbdtest: done", timeout=10, start=mark)
            s.wait_for("opaline:/home$ ", timeout=10, start=mark)
        mark = len(s.text())
        s.type("loadkeys nosuch\n")
        if not s.wait_for("no such layout", timeout=20, start=mark):
            problems.append("loadkeys with an unknown name did not say \"no such layout\"")
        if not problems:
            s.type("exit\n")
            deadline = time.time() + 20
            while s.proc.poll() is None and time.time() < deadline:
                time.sleep(0.2)
            if s.proc.poll() is None:
                problems.append("\"exit\" did not power the machine off (QEMU still running)")
        return not problems, s.text(), problems
    finally:
        s.close()
        os.remove(path)


# ---- the screen and /dev/fb0 (E8.3) ----------------------------------------

FB_BG = (0x12, 0x34, 0x56)             # what /apps/fbtest paints the whole screen with
FB_SQUARES = [("red", (255, 0, 0)), ("green", (0, 255, 0)), ("blue", (0, 0, 255)), ("white", (255, 255, 255))]
CONSOLE_BG = (0x0E, 0x14, 0x24)        # kernel/console.h COLOR_BACKGROUND
FB_LINE = "fbtest: this line is written while the program owns the screen"


def fb_square_origin(i, w, h):
    """Top-left corner of fbtest's i-th square: 32 pixels from the corners (red, green, blue, white)."""
    return (32 if i % 2 == 0 else w - 96, 32 if i < 2 else h - 96)


def fb_expected(w, h):
    """The picture fbtest paints, as RGB bytes."""
    px = bytearray(bytes(FB_BG) * (w * h))
    for i, (_, color) in enumerate(FB_SQUARES):
        x, y = fb_square_origin(i, w, h)
        for r in range(64):
            at = ((y + r) * w + x) * 3
            px[at:at + 64 * 3] = bytes(color) * 64
    return bytes(px)


def fb_picture_problems(what, screen, w, h):
    """Why `screen` is not exactly fbtest's picture ([] if it is): the console must not have drawn on it."""
    sw, sh, px = screen
    if (sw, sh) != (w, h):
        return [f"{what}: the screen is {sw}x{sh}, /dev/fb0 says {w}x{h}"]
    want = fb_expected(w, h)
    if px == want:
        return []
    bad = [i // 3 for i in range(0, len(px), 3) if px[i:i + 3] != want[i:i + 3]]
    return [f"{what}: {len(bad)} pixels differ from the picture, the first at ({bad[0] % w}, {bad[0] // w})"]


def fb_pixel(screen, x, y):
    w, _, px = screen
    return tuple(px[(y * w + x) * 3:(y * w + x) * 3 + 3])


def fb_rows_equal(a, b, r0, r1):
    """True if console rows [r0, r1) have the same pixels on two screens (full width)."""
    w = a[0]
    y0, y1 = CONSOLE_MARGIN + r0 * CELL_H, CONSOLE_MARGIN + r1 * CELL_H
    return a[0] == b[0] and a[1] == b[1] and a[2][y0 * w * 3:y1 * w * 3] == b[2][y0 * w * 3:y1 * w * 3]


def decode_png(path):
    """(width, height, RGB bytes) of an 8-bit RGB or RGBA PNG, no interlace (VBoxManage's screenshotpng)."""
    import struct
    import zlib
    with open(path, "rb") as f:
        data = f.read()
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    pos, idat, w = 8, b"", 0
    while pos < len(data):
        n, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + n]
        if kind == b"IHDR":
            w, h, depth, ctype, _, _, interlace = struct.unpack(">IIBBBBB", body)
            assert depth == 8 and ctype in (2, 6) and interlace == 0, (depth, ctype, interlace)
        elif kind == b"IDAT":
            idat += body
        pos += 12 + n
    bpp = 3 if ctype == 2 else 4
    raw, stride = zlib.decompress(idat), w * bpp
    out, prev = bytearray(), bytearray(stride)
    for y in range(h):
        ft = raw[y * (stride + 1)]
        row = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = row[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            if ft == 1:
                row[i] = (row[i] + a) & 255
            elif ft == 2:
                row[i] = (row[i] + b) & 255
            elif ft == 3:
                row[i] = (row[i] + (a + b) // 2) & 255
            elif ft == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                row[i] = (row[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        out += row
        prev = row
    if bpp == 4:
        out = bytearray(b for i, b in enumerate(out) if i % 4 != 3)
    return w, h, bytes(out)


def fb_scenarios(d, problems):
    """Stage E8.3, on a machine driven by `d` (QEMU or VirtualBox): a program takes the screen and paints it,
    and the console comes back whole when it gives the screen back (KD_TEXT), when it exits without giving
    it back, and when it is killed. d: serial(), wait(needle, start, timeout) -> end or -1, line(text),
    enter(), ctrl_c(), screen() -> (w, h, RGB bytes)."""
    mark = len(d.serial())
    d.line("fbtest info")
    end = d.wait("opaline:/home$ ", mark, 30)
    m = re.search(r"^fbtest: (\d+)x(\d+) bpp=32 pitch=(\d+) .*id=OpalineFB\r?$", d.serial()[mark:], re.M)
    if end < 0 or not m:
        problems.append("`fbtest info`: no \"fbtest: WxH bpp=32 ... id=OpalineFB\" line")
        return
    w, h = int(m.group(1)), int(m.group(2))
    # an empty text screen: row 0 "echo before", row 1 its output, row 2 the prompt
    for cmd in ("fbtest clear", "echo before"):
        mark = len(d.serial())
        d.line(cmd)
        d.wait("opaline:/home$ ", mark, 30)
    time.sleep(1.0)
    base = d.screen()
    if (base[0], base[1]) != (w, h):
        problems.append(f"the screen is {base[0]}x{base[1]}, /dev/fb0 says {w}x{h}")
        return
    if last_text_row(base) != 2:
        problems.append(f"before: the prompt is on row {last_text_row(base)}, not 2 (the screen was not cleared)")
        return

    def picture(what):
        mark = len(d.serial())
        d.line(f"fbtest {what}")
        if d.wait("FBTEST_PAINTED", mark, 30) < 0:
            problems.append(f"fbtest {what}: \"FBTEST_PAINTED\" not printed")
            return None
        time.sleep(0.5)
        problems.extend(fb_picture_problems(f"fbtest {what}: just painted", d.screen(), w, h))
        time.sleep(1.5)   # the console keeps writing meanwhile (the cursor blinks): into its copy, not the screen
        problems.extend(fb_picture_problems(f"fbtest {what}: 1.5 s later", d.screen(), w, h))
        return mark

    def back(what, mark):
        """The console is whole again: rows 0 and 1 as before, the text screen's background."""
        if d.wait("opaline:/home$ ", mark, 30) < 0:
            problems.append(f"{what}: the shell prompt did not come back")
            return None
        time.sleep(1.0)
        screen = d.screen()
        if not fb_rows_equal(base, screen, 0, 2):
            problems.append(f"{what}: rows 0-1 of the console are not as before")
        if fb_pixel(screen, w - 200, h // 2) != CONSOLE_BG or fb_pixel(screen, w - 50, 50) != CONSOLE_BG:
            problems.append(f"{what}: the screen is not the console's after the program ended")
        return screen

    # 1. gives the screen back with KD_TEXT
    mark = picture("paint")
    if mark is None:
        return
    d.enter()
    if d.wait("FBTEST_DONE paint", mark, 30) < 0:
        problems.append("fbtest paint: \"FBTEST_DONE paint\" not printed")
    screen = back("fbtest paint", mark)
    if screen:
        # the line written while the program owned the screen was kept: it is on the screen, as echo draws it
        mark = len(d.serial())
        d.line("echo " + FB_LINE)
        d.wait("opaline:/home$ ", mark, 30)
        time.sleep(1.0)
        screen = d.screen()
        # fbtest's rows: 2 prompt+command, 3 the mode line, 4 FB_LINE; echo's output follows FBTEST_DONE
        echo_row = last_text_row(screen) - 1
        if not same_cells(screen, 4, echo_row, len(FB_LINE)):
            problems.append("fbtest paint: the line written while the program owned the screen is not on the screen after it "
                            "(row 4 differs from what echo prints)")
    # 2. exits without KD_TEXT: the kernel gives the screen back
    mark = picture("leak")
    if mark is None:
        return
    d.enter()
    d.wait("FBTEST_DONE leak", mark, 30)
    back("fbtest leak (no KD_TEXT)", mark)
    # 3. is killed with the screen taken
    mark = picture("hold")
    if mark is None:
        return
    d.ctrl_c()
    back("fbtest hold killed with Ctrl+C", mark)


class FbQemu:
    def __init__(self, s):
        self.s = s

    def serial(self):
        return self.s.text()

    def wait(self, needle, start, timeout):
        return self.s.text().find(needle, start) + len(needle) if self.s.wait_for(needle, timeout, start) else -1

    def line(self, text):
        self.s.type(text + "\n")

    def enter(self):
        self.s.key("ret")

    def ctrl_c(self):
        self.s.key("ctrl-c")

    def screen(self):
        return self.s.pixels()


def fb_test():
    """Stage E8.3 in QEMU: /dev/fb0 and the console giving the screen up and taking it back, checked on
    the pixels of the screen dump (fb_scenarios)."""
    path = os.path.join(BUILD, "fb.img")
    build.make_image(path)
    s = QemuSession(path, log_name="serial-fb.log")
    try:
        if not s.wait_for("opaline:/home$ ", timeout=QEMU_TIMEOUT):
            return False, s.text(), ["the shell prompt never appeared"]
        problems = []
        fb_scenarios(FbQemu(s), problems)
        if not problems:
            s.type("exit\n")
            deadline = time.time() + 20
            while s.proc.poll() is None and time.time() < deadline:
                time.sleep(0.2)
            if s.proc.poll() is None:
                problems.append("\"exit\" did not power the machine off (QEMU still running)")
        return not problems, s.text(), problems
    finally:
        s.close()
        os.remove(path)


# ---- VirtualBox ---------------------------------------------------------

def vbox(*args, check=True):
    exe = find("VBoxManage", VBOX_DIRS)
    result = subprocess.run([exe, *args], capture_output=True, text=True)
    if check and result.returncode != 0:
        sys.exit(f"ERROR: VBoxManage {' '.join(args)}\n{result.stderr.strip()}")
    return result.stdout


def vbox_state():
    out = vbox("showvminfo", VM_NAME, "--machinereadable", check=False)
    for line in out.splitlines():
        if line.startswith("VMState="):
            return line.split("=", 1)[1].strip('"')
    return None   # the query itself failed (VBoxSVC busy): unknown


def vbox_running():
    """True unless VirtualBox says, twice in a row, that the VM is off. A single answer is not
    trusted: now and then a query reports the VM as stopped while it runs, and the test then
    powered off a healthy VM in the middle of the boot."""
    for attempt in range(2):
        state = vbox_state()
        if state is None or state not in ("poweroff", "aborted", "saved"):
            return True
        if attempt == 0:
            time.sleep(1)
    return False


# The VirtualBox test boots its own disk, with a command line (build/opaline.img has none and
# must boot fast); afterwards the VM gets back the disk and serial log it had before the test.
VBOX_TEST_IMAGE = os.path.join(BUILD, "vbox-test.img")
VBOX_TEST_VMDK = os.path.join(BUILD, "vbox-test.vmdk")


def vbox_exists():
    return f'"{VM_NAME}"' in vbox("list", "vms")


def vbox_attach(vmdk):
    """Puts `vmdk` on the VM's SATA port 0 (the VM must be off). VirtualBox may hold the VM's
    session lock for a few seconds after a power-off, so a refusal is retried."""
    exe = find("VBoxManage", VBOX_DIRS)
    cmd = [exe, "storageattach", VM_NAME, "--storagectl", "SATA", "--port", "0", "--device", "0",
           "--type", "hdd", "--medium", vmdk]
    for _ in range(15):
        result = subprocess.run(cmd, capture_output=True, text=True)
        if result.returncode == 0:
            return
        time.sleep(1)
    sys.exit(f"ERROR: VBoxManage storageattach {vmdk}\n{result.stderr.strip()}")


def vbox_drop_test_disk():
    """Gives the VM its normal disk back, unregisters the test disk and deletes its files."""
    if vbox_exists():
        vbox_attach(VMDK)
    if os.path.isfile(VBOX_TEST_VMDK):
        vbox("closemedium", "disk", VBOX_TEST_VMDK, check=False)
    for path in (VBOX_TEST_VMDK, VBOX_TEST_IMAGE, os.path.splitext(VBOX_TEST_IMAGE)[0] + ".cmdline.txt"):
        if os.path.isfile(path):
            os.remove(path)


def vbox_setup():
    """The VM's disk on SATA port 0 and its serial-port mode ("file,<path>"), or None for each when
    the VM or the setting is missing. A test saves them and puts them back with vbox_restore_setup."""
    if not vbox_exists():
        return None, None
    disk = uart = None
    for line in vbox("showvminfo", VM_NAME, "--machinereadable", check=False).splitlines():
        key, _, value = line.partition("=")
        value = value.strip('"').replace("\\\\", "\\")   # paths come with their backslashes doubled
        if key == '"SATA-0-0"' and value != "none":
            disk = value
        elif key == "uartmode1" and value.startswith("file,"):
            uart = value
    return disk, uart


def vbox_restore_setup(saved):
    """Puts back the disk and serial log a test found on the VM. The VM is shared by every checkout
    of the project (the main one and its worktrees): a test run from a worktree must not leave it
    pointing there, or removing the worktree leaves a VM that cannot start. A disk or log folder
    that no longer exists is not put back."""
    disk, uart = saved
    if not vbox_exists():
        return
    if disk and os.path.isfile(disk):
        vbox_attach(disk)
    if uart and os.path.isdir(os.path.dirname(uart[len("file,"):])):
        vbox("modifyvm", VM_NAME, "--uart-mode1", "file", uart[len("file,"):], check=False)


def vbox_prepare(serial_log, vmdk=VMDK):
    need_image()
    if not os.path.isfile(VMDK):
        sys.exit("ERROR: build/opaline.vmdk not found. Run: python tools/build.py")
    if not vbox_exists():
        print(f"Creating VirtualBox VM '{VM_NAME}'...")
        vbox("createvm", "--name", VM_NAME, "--ostype", "Other_64", "--register")
        vbox("modifyvm", VM_NAME, "--firmware", "efi", "--memory", "512", "--cpus", "1",
             "--graphicscontroller", "vmsvga", "--vram", "32", "--audio-enabled", "off",
             "--nic1", "none", "--boot1", "disk", "--boot2", "none", "--boot3", "none", "--boot4", "none")
        vbox("storagectl", VM_NAME, "--name", "SATA", "--add", "sata", "--controller", "IntelAhci",
             "--portcount", "1")
    vbox_attach(vmdk)
    vbox("modifyvm", VM_NAME, "--ioapic", "on",   # the kernel takes keyboard interrupts from the I/O APIC
         "--uart1", "0x3F8", "4", "--uart-mode1", "file", serial_log,
         "--rtc-use-utc", "on")   # the RTC holds UTC, as the kernel expects


def vbox_run(cmdline):
    if cmdline is not None:
        sys.exit("ERROR: --cmdline is only supported with QEMU")
    log = os.path.join(BUILD, "serial-vbox.log")
    if vbox_running():
        print(f"Powering off the running '{VM_NAME}' VM...")
        vbox("controlvm", VM_NAME, "poweroff")
        time.sleep(2)
    vbox_prepare(log)
    vbox("startvm", VM_NAME, "--type", "gui")
    print(f"VirtualBox started. Serial log: {os.path.relpath(log, ROOT)}")


def vbox_test(cmdline):
    """Boots the VM headless from its own disk (VBOX_TEST_IMAGE with `cmdline`; the normal disk if
    None), waits for the end of the boot, then types "exit" and expects the VM to power off."""
    log = os.path.join(BUILD, "serial-vbox.log")
    if vbox_running():
        sys.exit(f"ERROR: the '{VM_NAME}' VM is already running. Close it and run the test again.")
    saved = vbox_setup()
    vmdk = VMDK
    if cmdline is not None:
        vbox_drop_test_disk()   # left over from an interrupted run
        build.make_image(VBOX_TEST_IMAGE, cmdline)
        build.write_vmdk(VBOX_TEST_IMAGE, VBOX_TEST_VMDK)
        vmdk = VBOX_TEST_VMDK
    try:
        vbox_prepare(log, vmdk)
        if os.path.isfile(log):
            os.remove(log)
        vbox("startvm", VM_NAME, "--type", "headless")
        text = wait_for_done(log, vbox_running, VBOX_TIMEOUT)
        if BOOT_OK not in text:
            return text, log
        # type "exit" + Enter into the shell: the VM must power itself off (ACPI)
        deadline = time.time() + 30
        while "opaline:/home$ " not in read_log(log) and time.time() < deadline:
            time.sleep(0.25)
        vbox("controlvm", VM_NAME, "keyboardputstring", "exit", check=False)
        vbox("controlvm", VM_NAME, "keyboardputscancode", "1c", "9c", check=False)   # Enter
        deadline = time.time() + 30
        while vbox_running() and time.time() < deadline:
            time.sleep(0.5)
        text = read_log(log)
        if vbox_running():
            text += "\n[vm.py: the VM did not power off]\n"
        return text, log
    finally:
        if vbox_running():
            vbox("controlvm", VM_NAME, "poweroff", check=False)
        if vmdk != VMDK:
            vbox_drop_test_disk()
        vbox_restore_setup(saved)


def vbox_input_test():
    """Stage E8.1 in VirtualBox: the evdev keyboard path (/dev/input/event0). Boots the normal disk
    headless, runs /apps/inputtest in the shell, then sends one key at a time as set-1 scan codes
    (`VBoxManage controlvm ... keyboardputscancode`) and waits for the events it must print before
    the next key. VBoxManage has no command that moves the mouse (only the Main API's IMouse
    does), so the mouse rows run in QEMU alone (input_test)."""
    ev = lambda n, t, c, v: f"event {n} type={t} code={c} value={v}"
    key = lambda code: [ev(0, 1, code, 1), ev(0, 1, code, 0)]       # every key: press, then release
    # (what, scan codes, expected): each expected line must appear whole, in this order, after the previous one
    table = [
        ("plain key", ["1e", "9e"], key(30)),                       # KEY_A
        ("AltGr", ["e0", "38", "e0", "b8"], key(100)),              # KEY_RIGHTALT
        ("ABNT2 slash", ["73", "f3"], key(89)),                     # KEY_RO
        ("escape ends the program", ["01", "81"], ["inputtest: tty quiet during the grab", "INPUTTEST_DONE"]),
    ]
    log = os.path.join(BUILD, "serial-vbox-input.log")
    if vbox_running():
        sys.exit(f"ERROR: the '{VM_NAME}' VM is already running. Close it and run the test again.")

    def wait_log(needle, start, timeout, whole=False):
        """The position just past `needle` in the serial output after `start`, or -1; `whole`: only a
        line that is exactly `needle` counts."""
        deadline = time.time() + timeout
        while True:
            if whole:
                found = line_end(read_log(log), needle, start)
                if found >= 0:
                    return found
            else:
                found = read_log(log).find(needle, start)
                if found >= 0:
                    return found + len(needle)
            if time.time() >= deadline or not vbox_running():
                return -1
            time.sleep(0.25)

    def enter(text):
        vbox("controlvm", VM_NAME, "keyboardputstring", text, check=False)
        vbox("controlvm", VM_NAME, "keyboardputscancode", "1c", "9c", check=False)   # Enter

    saved = vbox_setup()
    try:
        vbox_prepare(log)
        if os.path.isfile(log):
            os.remove(log)
        vbox("startvm", VM_NAME, "--type", "headless")
        text = wait_for_done(log, vbox_running, VBOX_TIMEOUT)
        if BOOT_OK not in text:
            return False, text, ["the boot did not finish"]
        pos = wait_log("opaline:/home$ ", 0, 30)
        if pos < 0:
            return False, read_log(log), ["the shell prompt never appeared"]
        enter("inputtest")
        if wait_log("inputtest: ready", pos, 60) < 0:
            return False, read_log(log), ["\"inputtest: ready\" not printed"]
        problems = []
        for what, codes, expected in table:
            pos = len(read_log(log))
            vbox("controlvm", VM_NAME, "keyboardputscancode", *codes, check=False)
            for want in expected:
                pos = wait_log(want, pos, 10, whole=True)
                if pos < 0:
                    problems.append(f"{what}: {want!r} not printed")
                    break
            if problems:
                break
        else:
            # the program restored the terminal and flushed the keys: the prompt comes back, then "exit"
            if wait_log("opaline:/home$ ", pos, 20) < 0:
                problems.append("the shell prompt did not come back after INPUTTEST_DONE")
        if not problems:
            enter("exit")
            deadline = time.time() + 30
            while vbox_running() and time.time() < deadline:
                time.sleep(0.5)
            if vbox_running():
                problems.append("\"exit\" did not power the VM off")
        return not problems, read_log(log), problems
    finally:
        if vbox_running():
            vbox("controlvm", VM_NAME, "poweroff", check=False)
        vbox_restore_setup(saved)


# set-1 scan codes of the keys LAYOUT_CASES uses (the keys of a US keyboard, which every layout shares)
SET1 = {"a": "1e", "b": "30", "c": "2e", "e": "12", "n": "31", "o": "18", "r": "13", "u": "16", "x": "2d",
        "y": "15", "6": "07", "comma": "33", "spc": "39", "apostrophe": "28", "semicolon": "27",
        "grave_accent": "29", "bracket_left": "1a", "ro": "73", "backspace": "0e", "ret": "1c"}
SET1_MODIFIERS = {"shift": ["2a"], "alt_r": ["e0", "38"]}


def set1_codes(key):
    """The scan codes that press and release a key given as "a", "shift-6" or "alt_r-comma"."""
    *mods, name = key.split("-")
    code = SET1[name]
    down = [c for m in mods for c in SET1_MODIFIERS[m]]
    up = []
    for m in reversed(mods):
        c = SET1_MODIFIERS[m]
        up += c[:-1] + [f"{int(c[-1], 16) | 0x80:02x}"]
    return down + [code, f"{int(code, 16) | 0x80:02x}"] + up


def vbox_layouts_test():
    """Stage E8.2 in VirtualBox: the same cases as layouts_test for ABNT2 and US-International, the keys
    sent as set-1 scan codes (`VBoxManage controlvm ... keyboardputscancode`), the shell commands as text
    (`keyboardputstring`; the layout in force is switched with loadkeys, so they stay US ASCII)."""
    log = os.path.join(BUILD, "serial-vbox-layouts.log")
    if vbox_running():
        sys.exit(f"ERROR: the '{VM_NAME}' VM is already running. Close it and run the test again.")

    def wait_log(needle, start, timeout, whole=False):
        deadline = time.time() + timeout
        while True:
            if whole:
                found = line_end(read_log(log), needle, start)
                if found >= 0:
                    return found
            else:
                found = read_log(log).find(needle, start)
                if found >= 0:
                    return found + len(needle)
            if time.time() >= deadline or not vbox_running():
                return -1
            time.sleep(0.25)

    def enter(text):
        vbox("controlvm", VM_NAME, "keyboardputstring", text, check=False)
        vbox("controlvm", VM_NAME, "keyboardputscancode", "1c", "9c", check=False)   # Enter

    saved = vbox_setup()
    try:
        vbox_prepare(log)
        if os.path.isfile(log):
            os.remove(log)
        vbox("startvm", VM_NAME, "--type", "headless")
        text = wait_for_done(log, vbox_running, VBOX_TIMEOUT)
        if BOOT_OK not in text:
            return False, text, ["the boot did not finish"]
        pos = wait_log("opaline:/home$ ", 0, 30)
        if pos < 0:
            return False, read_log(log), ["the shell prompt never appeared"]
        problems = []
        for layout in ("abnt2", "us-intl"):
            enter(f"loadkeys {layout}")
            pos = wait_log(f"loadkeys: {layout}", pos, 30)
            if pos < 0:
                problems.append(f"loadkeys {layout}: not confirmed")
                break
            enter("kbdtest")
            pos = wait_log("kbdtest: ready", pos, 30)
            if pos < 0:
                problems.append(f"{layout}: kbdtest did not start")
                break
            for what, keys, text in LAYOUT_CASES[layout]:
                pos = len(read_log(log))
                codes = [c for key in keys.split() for c in set1_codes(key)] + set1_codes("ret")
                vbox("controlvm", VM_NAME, "keyboardputscancode", *codes, check=False)
                want = kbdtest_line(text)
                if wait_log(want, pos, 15, whole=True) < 0:
                    got = re.search(r"^kbdtest: \d+ bytes:.*$", read_log(log)[pos:], re.M)
                    problems.append(f"{layout}, {what}: {want!r} not printed"
                                    + (f" (got {got.group(0)!r})" if got else ""))
            enter("q")
            for want in ("kbdtest: done", "opaline:/home$ "):
                found = wait_log(want, pos, 15)
                pos = found if found >= 0 else pos
        if not problems:
            enter("exit")
            deadline = time.time() + 30
            while vbox_running() and time.time() < deadline:
                time.sleep(0.5)
            if vbox_running():
                problems.append("\"exit\" did not power the VM off")
        return not problems, read_log(log), problems
    finally:
        if vbox_running():
            vbox("controlvm", VM_NAME, "poweroff", check=False)
        vbox_restore_setup(saved)


class FbVbox:
    def __init__(self, log):
        self.log = log

    def serial(self):
        return read_log(self.log)

    def wait(self, needle, start, timeout):
        deadline = time.time() + timeout
        while True:
            found = read_log(self.log).find(needle, start)
            if found >= 0:
                return found + len(needle)
            if time.time() >= deadline or not vbox_running():
                return -1
            time.sleep(0.25)

    def line(self, text):
        vbox("controlvm", VM_NAME, "keyboardputstring", text, check=False)
        self.enter()

    def enter(self):
        vbox("controlvm", VM_NAME, "keyboardputscancode", "1c", "9c", check=False)

    def ctrl_c(self):
        vbox("controlvm", VM_NAME, "keyboardputscancode", "1d", "2e", "ae", "9d", check=False)

    def screen(self):
        out = os.path.join(BUILD, "vbox-screen.png")
        if os.path.isfile(out):
            os.remove(out)
        vbox("controlvm", VM_NAME, "screenshotpng", out)
        time.sleep(0.3)
        return decode_png(out)


def vbox_fb_test():
    """Stage E8.3 in VirtualBox: the same scenarios as fb_test, on the pixels of VBoxManage's screenshot."""
    log = os.path.join(BUILD, "serial-vbox-fb.log")
    if vbox_running():
        sys.exit(f"ERROR: the '{VM_NAME}' VM is already running. Close it and run the test again.")
    saved = vbox_setup()
    try:
        vbox_prepare(log)
        if os.path.isfile(log):
            os.remove(log)
        vbox("startvm", VM_NAME, "--type", "headless")
        text = wait_for_done(log, vbox_running, VBOX_TIMEOUT)
        if BOOT_OK not in text:
            return False, text, ["the boot did not finish"]
        d = FbVbox(log)
        if d.wait("opaline:/home$ ", 0, 30) < 0:
            return False, read_log(log), ["the shell prompt never appeared"]
        problems = []
        fb_scenarios(d, problems)
        if not problems:
            d.line("exit")
            deadline = time.time() + 30
            while vbox_running() and time.time() < deadline:
                time.sleep(0.5)
            if vbox_running():
                problems.append("\"exit\" did not power the VM off")
        return not problems, read_log(log), problems
    finally:
        if vbox_running():
            vbox("controlvm", VM_NAME, "poweroff", check=False)
        vbox_restore_setup(saved)


SESSION_TESTS = [("shell", "qemu", shell_test), ("persistence", "qemu", persistence_test),
                 ("powercut", "qemu", powercut_test), ("python", "qemu", python_test),
                 ("repl", "qemu", repl_test), ("cpython", "qemu", cpython_test),
                 ("input", "qemu", input_test), ("input", "vbox", vbox_input_test),
                 ("layouts", "qemu", layouts_test), ("layouts", "vbox", vbox_layouts_test),
                 ("framebuffer", "qemu", fb_test), ("framebuffer", "vbox", vbox_fb_test)]


# ---- main ---------------------------------------------------------------

def run_tests(target, only=None):
    """only: a set of case names (the `name` field of TESTS and SESSION_TESTS); None runs all."""
    runners = {"qemu": qemu_test, "vbox": vbox_test}
    failed = 0
    ran = 0
    # VirtualBox first: it is the more timing-sensitive emulator, so it runs before the QEMU
    # cases write their variant images
    for name, emu, cmdline, expect, forbid, *extra in sorted(TESTS, key=lambda t: t[1] != "vbox"):
        if target not in ("all", emu) or (only and name not in only):
            continue
        ran += 1
        start = time.time()
        text, log = runners[emu](cmdline, *extra)
        missing = [e for e in expect if e not in text]
        present = [f for f in forbid if f in text]
        ok = not missing and not present
        failed += not ok
        print(f"{'TEST_OK' if ok else 'TEST_FAILED'} {emu}/{name}  ({time.time() - start:.1f} s)", flush=True)
        for m in missing:
            print(f"    missing:    {m!r}")
        for p in present:
            print(f"    unexpected: {p!r}")
        if not ok:
            keep = os.path.join(BUILD, f"failed-{emu}-{name}.log")
            shutil.copyfile(log, keep) if os.path.isfile(log) else None
            print(f"    serial log: {os.path.relpath(keep, ROOT)}")
    for name, emu, fn in SESSION_TESTS:
        if target not in ("all", emu) or (only and name not in only):
            continue
        ran += 1
        start = time.time()
        ok, text, problems = fn()
        failed += not ok
        print(f"{'TEST_OK' if ok else 'TEST_FAILED'} {emu}/{name}  ({time.time() - start:.1f} s)", flush=True)
        for p in problems:
            print(f"    {p}")
        if not ok:
            keep = os.path.join(BUILD, f"failed-{emu}-{name}.log")
            with open(keep, "w", encoding="utf-8") as f:
                f.write(text)
            print(f"    serial log: {os.path.relpath(keep, ROOT)}")
    if not ran:
        print("ERROR: no test case ran")
        return 1
    return failed


def main():
    ap = argparse.ArgumentParser(description="Run and test OpalineOS")
    sub = ap.add_subparsers(dest="action", required=True)
    r = sub.add_parser("run")
    r.add_argument("target", nargs="?", default="qemu", choices=["qemu", "vbox"])
    r.add_argument("--cmdline")
    t = sub.add_parser("test")
    t.add_argument("target", nargs="?", default="all", choices=["qemu", "vbox", "all"])
    t.add_argument("--only", metavar="NAME[,NAME...]", help="run only these cases (by name)")
    s = sub.add_parser("screenshot")
    s.add_argument("out")
    s.add_argument("--cmdline")
    args = ap.parse_args()

    if args.action == "run":
        (qemu_run if args.target == "qemu" else vbox_run)(args.cmdline)
    elif args.action == "screenshot":
        screenshot(args.out, args.cmdline)
    else:
        only = {n.strip() for n in args.only.split(",") if n.strip()} if args.only else None
        known = {t[0] for t in TESTS} | {t[0] for t in SESSION_TESTS}
        if only and only - known:
            sys.exit(f"ERROR: unknown test name(s) in --only: {', '.join(sorted(only - known))} "
                     f"(known: {', '.join(sorted(known))})")
        sys.exit(1 if run_tests(args.target, only) else 0)


if __name__ == "__main__":
    main()
