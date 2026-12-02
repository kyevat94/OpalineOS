# OpalineOS

A light, fast and modern operating system with its own kernel, where **Python is at the center**:
the desktop and the apps are written in Python (official CPython) using `opaline-relief`, the
system's GUI toolkit.

> **Status:** stage **E7** — the official **CPython 3.14.7** runs on OpalineOS, with the
> interactive REPL on the console. Under it: a 64-bit kernel with memory management, a preemptive
> scheduler, isolated user processes, storage (AHCI disk, the journaled EFS3 file system with UTF-8
> file names, symbolic and hard links), a terminal and a small shell, and a **POSIX layer** that
> implements the Linux x86-64 system calls, so ordinary C programs built against **musl** run
> unmodified, statically linked or through the dynamic linker. E7 added a dynamic Python
> (`libpython3.14.so` and 50 extension modules, with a static `python3-static` as a fallback),
> zlib, SQLite and libffi (`ctypes`), complete AF_UNIX sockets, named pipes, `/dev/shm`
> (`multiprocessing`) and `#!` scripts. **41 modules of CPython's own test suite pass**, with every
> skipped test listed under its reason in
> [`tests/python/cpython_tests.txt`](tests/python/cpython_tests.txt). A normal boot goes straight to
> the shell (about 4 s in QEMU); with `selftest` on the boot command line, self-tests for memory,
> scheduling, user space, files, EFS3 and POSIX (628 checks) run first, and every automated boot test
> passes it.

![Python REPL](docs/screenshots/e7-repl.png)
> The full plan is in [`project.md`](project.md) (in Portuguese) and the toolkit API in
> [`opaline-relief.md`](opaline-relief.md).

## Requirements (Windows)

- Python 3
- LLVM (`clang`, `lld-link`): `winget install LLVM.LLVM`
- NASM (from the next stages on): `winget install NASM.NASM`
- QEMU (includes the OVMF UEFI firmware): `winget install SoftwareFreedomConservancy.QEMU`
- VirtualBox (optional, second test machine)

## Build, run and test

```
python tools/build.py              # builds build/opaline.img (add --clean for a fresh build;
                                   # the first build downloads musl 1.2.6 and checks its SHA-256)
python tools/vm.py run             # boots in QEMU (window)
python tools/vm.py run vbox        # boots in VirtualBox (creates the "OpalineOS" VM the first time)
python tools/vm.py test            # automated tests in QEMU and VirtualBox (boot, exceptions, shell,
                                   # power cut, Python, REPL and the CPython test-suite subset)
python tools/vm.py run --cmdline selftest         # boot with the self-tests, as the tests do
python tools/vm.py run --cmdline test=pagefault   # see the panic screen
python tools/efs3.py tree build/opaline.img        # list the files on the disk image (from the host)
```

The test prints `TEST_OK` / `TEST_FAILED` per emulator and exits with a non-zero code on failure.

## License

**GPL-3.0-or-later** for the system and **LGPL-3.0-or-later** for the libraries that apps import
(`opaline.relief`, `opaline.system`, `opaline.i18n`), so apps for OpalineOS can use any license.
See [`LICENSING.md`](LICENSING.md), [`COPYING`](COPYING) and [`COPYING.LESSER`](COPYING.LESSER).
