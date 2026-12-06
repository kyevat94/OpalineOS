# OpalineOS — the VirtualBox VM after a test run from a worktree

As of 2026-12-06 · after E8.1 · kernel 0.7.0-e7 · status: **done**, `tools/vm.py` only

## What happened

The project owner opened the VirtualBox VM "OpalineOS" after E8.1 was merged and pushed, and VirtualBox refused
to start it: `VERR_PATH_NOT_FOUND` on
`.claude\worktrees\agent-a1a45d5a85ada2a06\build\opaline.vmdk`.

E8.1's full suite had run from that worktree. Every VirtualBox test points the VM at the `build/opaline.vmdk` of
the checkout that runs it, and at a serial log in its `build/`, and left it there. Once the worktree was removed,
the VM pointed at a disk and a log folder that no longer existed.

There is one VM for every checkout of the project: the main one and the worktrees sessions make for their stages.
So a test must not leave it pointing at the checkout it ran from.

## The fix

- `vbox_setup()` reads the VM's disk on SATA port 0 and its serial-port mode (`showvminfo --machinereadable`).
- `vbox_test` and `vbox_input_test` read them before the test, and `vbox_restore_setup()` puts them back at the
  end, after the VM is off and any test disk is gone.
- A disk that no longer exists, or a log whose folder no longer exists, is not put back. The VM then keeps the
  disk and log of the checkout that ran the test. So a run from the main checkout also repairs a VM left on a
  removed worktree.
- `vm.py run vbox` still points the VM at the checkout that runs it: that is what the command is for.

The VM was repaired by hand first: `main` was rebuilt, `vbox/fast-boot` was run from it, and the stale disk was
unregistered (`closemedium`).

## Verification

All in VirtualBox, with the VM on the main checkout's disk and log before each run:

- From a scratch worktree (`main` at `87791e0`, the main image copied in, a fresh VMDK): `vbox/fast-boot` and
  `vbox/input` passed, and the VM was back on the main checkout's disk and `serial-vbox.log` afterwards.
- Negative gate: the fix set aside in that worktree, `vbox/fast-boot` passed and left the VM on the worktree's
  disk and log, as before the fix. The fix was put back.
- The worktree was removed with the VM still on its disk, the owner's case. `vbox/fast-boot` from the main
  checkout passed and left the VM on the main checkout's disk and log.
- `vbox/boot` (its own test disk with a command line) from the main checkout: passed (373 s); the VM was back on
  the main checkout's disk and log, and the test disk was unregistered and its files deleted.

The full suite was not run: only the VirtualBox tests changed, and every one of them ran.
