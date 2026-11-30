# OpalineOS — fast boot (E7 sub-stage)

As of 2026-11-29 · after E7 · kernel 0.7.0-e7 · status: **done**, pushed to GitHub on 2026-11-29 (`3afa0c0`)

## Summary

The boot self-tests no longer run on every boot. A normal boot goes straight to the shell; the
self-tests run only when the boot command line contains the word `selftest`, which `tools/vm.py`
passes in every automated test that checks them. Test coverage is unchanged and the full suite is
green.

| Boot (QEMU, headless, fresh disk) | Until the shell prompt | `posixtest` ran |
|---|---|---|
| Before (every boot ran the self-tests) | 51.1 s, 50.5 s | yes |
| After, normal boot | 4.1 s, 4.0 s | no |
| After, with `selftest` | 53.6 s | yes |

Times are from QEMU's start to `opaline:/home$ ` on the serial port, from a scratch script that boots
a fresh copy of the image.

## What changed

- **Kernel** (`kernel/main.c`): `selftest = has_word(bi->cmdline, "selftest")` gates `mm_selftest`,
  `sched_selftest`, `user_selftest`, `/apps/fstest`, `posix_selftest`, their `TEST_OK E2`…`E6`
  markers, the `int3` breakpoint check and the informational lines. The `test=...` words work with
  or without `selftest`. `TEST_OK boot complete` is printed in both modes, since `vm.py` waits for
  it.
- **Final console line**: `OpalineOS 0.7.0-e7 ready.` in a normal boot,
  `Boot self-tests passed (OpalineOS 0.7.0-e7).` when the self-tests ran. Both are built from
  `OPALINE_VERSION`.
- **Informational prints**. A normal boot shows only the header, the `Memory:` line, the ACPI, clock,
  disk and root file system lines, and the final line. If the command line is not empty, it is shown
  too. With `selftest`, everything the boot tests check is printed as before: `Hello, OpalineOS!`,
  the UTF-8 line, screen, kernel, RSDP, command line, GDT and page tables, timer, system calls. The
  detailed memory map goes to the serial log in both modes, as a debugging aid.
- **`tools/vm.py`**: a `SELFTEST` constant. It is passed by both boot tests (which now also expect the
  `Boot self-tests passed` line), the 9 exception tests, `tty-echo`, `persistence` (whose
  `/home/persist.txt` counter is written by `fstest`) and both boots of each `powercut` point. Only
  `test=powercut:N` is blanked for the repair boot, so `fstest` still runs on the repaired disk.
  `shell`, `python`, `repl` and `cpython` only need the shell, so they boot without `selftest` and
  start faster.
- **VirtualBox**: `build/opaline.img` has no command line and must boot fast, so the VirtualBox test
  writes its own disk with `selftest` (`build/vbox-test.img` and `vbox-test.vmdk`) and puts it on the
  VM's SATA port only for the test. Afterwards it gives the VM `opaline.vmdk` back, unregisters the
  test disk (`closemedium`) and deletes the files. `vbox_prepare` now always attaches the disk it is
  given, and retries while VirtualBox still holds the session lock after a power-off.
  `build.write_vmdk` takes the image and descriptor paths.

## Verification

- **Correction (2026-11-29, after the push).** The first version of this report said "fresh build", but
  the build was incremental. It also had no test for the kernel side (a kernel that ran the
  self-tests on every boot would have passed all 18 tests), and the normal boot had not been tried
  in VirtualBox. All three were done during E7.6: see [`e7.6-sigreturn.md`](e7.6-sigreturn.md).
- **Tests `fast-boot`** (QEMU and VirtualBox, added with the correction): the normal image must reach
  the shell without any self-test output. Negative gate: with `selftest` forced on in `kernel/main.c`,
  `qemu/fast-boot` fails (1 text missing, 9 unexpected).
- Incremental build (`python tools/build.py`).
- A normal QEMU boot reaches the prompt without running `posixtest` (the serial log has no
  `posixtest (/apps/posixtest)` line and no `TEST_OK E2`…`E6` markers).
- **Negative gate**: with the `vm.py` change set aside (`git apply -R` of its diff against `HEAD`), the
  QEMU boot test fails with 30 expected markers missing, from `Hello, OpalineOS!` to
  `TEST_OK E6 posix`. Restored afterwards.
- `python tools/vm.py test all`: **18 of 18 `TEST_OK`** (VirtualBox boot 269 s, QEMU boot 68 s, the
  9 exceptions, tty-echo, shell, persistence, powercut 1287 s, python, repl, cpython 2899 s). After
  the run, the VM is back on `opaline.vmdk` and no test disk is left registered.
