# OpalineOS — `posixtest` typed in the shell (after E7.11)

As of 2026-12-03 · after E7.11 · kernel 0.7.0-e7 · status: **done**, pushed to GitHub on 2026-12-04 (`3765ccf`)

## Summary

The project owner opened OpalineOS in VirtualBox, typed `posixtest` in the shell and got **18 failures**.
None of them was a kernel bug: `posixtest` had only ever run at boot (with `selftest` on the command line),
where the kernel starts it as `/apps/posixtest` and as the leader of its own session. Typed in the shell it is
neither, and two assumptions of the test broke. Both are fixed in the test, and the suite's `shell` test now
types `posixtest` and requires every check to pass. No kernel code changed.

## The two causes

- **17 failures: the program's own path.** Many checks run `posixtest` again (`execve`, `posix_spawn`,
  `fexecve`, `#!` scripts, a set-user-id copy, `env`), through `self_path`, which was `argv[0]`. The shell finds
  a name with no `/` in `$PATH` and passes the name as `argv[0]`, as shells do, so `self_path` was `posixtest`
  and every one of those checks failed with `ENOENT` (`errno 2`), or with a later error caused by it (the
  copy that was never made, the child that never ran). Fix: `find_self` takes the path the kernel ran from
  `AT_EXECFN` (already given by the kernel, as on Linux) when `argv[0]` has no `/`, and makes a relative path
  absolute, since some checks change directory.
- **1 failure: the terminal takeover checks.** They make a child take the terminal with
  `TIOCSCTTY` and then take it back. Taking it back needs a session leader, which `posixtest` is at boot and is
  not under the shell (the shell is), so the kernel answered `EPERM`, as Linux does. Worse, the first of them
  took the shell's own terminal away from its session. Fix: the two checks run only when `posixtest` leads its
  session, and otherwise say they were not run. They still run at boot, in every `boot` test.

Typed in the shell, `posixtest` now runs **629 checks with 0 failures** (the two terminal checks are left out
there); at boot it runs the same **631** as before.

## Verification

Reproduced first in a QEMU machine of its own, on a fresh disk (not the owner's VM): `posixtest` typed in the
shell gave the same 18 failures; `/apps/posixtest` and `/apps/posixtest-static` typed with their path gave one
each, the terminal check.

- **New check in the suite's `shell` test** (`tools/vm.py`, QEMU, fresh disk): after the other shell steps it
  types `cd /home` and `posixtest`, as a user does, and fails on any `FAIL` line or a missing `POSIXTEST_OK`
  (about 45 s more).
- **Negative gates** (QEMU, the `shell` test, each fix set aside alone, rebuilt, then restored and rebuilt):
  without `find_self`, 17 failures (`629 checks, 17 failures`); without the session-leader guard, 1 failure
  (`631 checks, 1 failures`, "and this test takes it back", `errno 1`). With both, it passes.
- **Full suite:** 21 of 21 in a single run on the final code (about 1 h 44 min, nothing else running; 41 CPython modules pass, `test_tarfile` 2203 s, `powercut` 1608 s, `shell` 96 s with `posixtest`); the `kernel/`, `tests/` and `tools/` diff was the same before and after.

## What this does not prove

- The `shell` test runs in QEMU only; VirtualBox runs `posixtest` at boot in its `boot` test, not typed in the
  shell. The owner's run was in VirtualBox; the causes do not depend on the emulator.
- Typed in the shell, the static `posixtest-static` was run by hand once (with its path), not by the suite.

## Open points

None new. The review findings and open points are unchanged; see
[`e7-substages.md`](e7-substages.md).
