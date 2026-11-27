# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The OpalineOS authors
"""Port of libffi (MIT license), the foreign function interface library behind Python's ctypes.

Builds libffi unmodified as a static library for x86-64 Linux on musl, without its configure
script or make. What configure produces for x86_64-linux-musl with clang is reproduced here:
  * include/ffi.h from include/ffi.h.in (TARGET X86_64, long double wider than double, no
    trampoline table) and ffitarget.h, a copy of src/x86/ffitarget.h;
  * fficonfig.h from fficonfig.h.in, with CONFIG below (the headers, functions and assembler
    features configure finds);
  * the sources of Makefile.am (libffi_la_SOURCES) plus configure.host's X86_64 list
    (src/x86/ffi64.c unix64.S ffiw64.c win64.S; the .S files go through clang).

Closures (the executable thunks ctypes callbacks are made of): configure turns on static
trampolines (FFI_EXEC_STATIC_TRAMP) for x86_64-*-linux-*, but their set-up (src/tramp.c) needs
/proc/<pid>/maps or a sealed temporary file mapped twice (memfd_create, fchmod, /proc/self/fd),
which OpalineOS does not have. It is left off, as with configure --disable-exec-static-tramp:
closures come from src/closures.c, which maps anonymous memory read+write+execute (OpalineOS lets
programs do that: kernel/mm/uvm.c checks no W^X for user space, unlike for the kernel). Its
SELinux check is turned off (FFI_MMAP_EXEC_SELINUX 0): there is no SELinux, and the check would
call statfs("/selinux"), which the kernel does not implement. The PaX check stays: it opens
/proc/self/status, which does not exist, and that means "no PaX".

    python tools/ports/libffi.py       # downloads (once), verifies and builds into build/sysroot

Output (build/sysroot): include/{ffi.h,ffitarget.h}, lib/libffi.a.
The tarball is the GitHub release asset of libffi/libffi v3.8.2. When the SHA-256 below was
recorded it matched the asset digest GitHub publishes for it (sha256:a699fda2..., in the release's
asset list); libffi publishes no signatures.
"""
import concurrent.futures
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tarfile
import urllib.request

VERSION = "3.8.2"
URL = f"https://github.com/libffi/libffi/releases/download/v{VERSION}/libffi-{VERSION}.tar.gz"
SHA256 = "a699fda2b090c4b46cb79cf60c4dacfce480eb05742c0de66acf3af174a47f92"

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
WORK = os.path.join(ROOT, "build", "ports")
SRC = os.path.join(WORK, "src", f"libffi-{VERSION}")
OBJ = os.path.join(WORK, "obj", f"libffi-{VERSION}")
GEN = os.path.join(OBJ, "gen")
SYSROOT = os.path.join(ROOT, "build", "sysroot")
LLVM = r"C:\Program Files\LLVM\bin"

# Makefile.am libffi_la_SOURCES, then configure.host's SOURCES for X86_64 (in src/x86)
SOURCES = ["src/prep_cif.c", "src/types.c", "src/raw_api.c", "src/java_raw_api.c", "src/closures.c",
           "src/tramp.c", "src/x86/ffi64.c", "src/x86/unix64.S", "src/x86/ffiw64.c", "src/x86/win64.S"]
# ffi.h.in substitutions (AC_SUBST)
SUBST = {
    "VERSION": VERSION, "TARGET": "X86_64", "HAVE_LONG_DOUBLE": "1", "FFI_EXEC_TRAMPOLINE_TABLE": "0",
    "FFI_VERSION_STRING": VERSION,
    "FFI_VERSION_NUMBER": str(sum(int(p) * m for p, m in zip(VERSION.split("."), (10000, 100, 1)))),
}
# fficonfig.h answers (everything else in fficonfig.h.in stays undefined)
CONFIG = {
    "EH_FRAME_FLAGS": '"a"', "HAVE_RO_EH_FRAME": "1", "HAVE_ALLOCA_H": "1", "HAVE_AS_CFI_PSEUDO_OP": "1",
    "HAVE_AS_X86_64_UNWIND_SECTION_TYPE": "1", "HAVE_AS_X86_PCREL": "1", "HAVE_DLFCN_H": "1",
    "HAVE_HIDDEN_VISIBILITY_ATTRIBUTE": "1", "HAVE_INT128": "1", "HAVE_INTTYPES_H": "1",
    "HAVE_LONG_DOUBLE": "1", "HAVE_MEMCPY": "1", "HAVE_MEMFD_CREATE": "1", "HAVE_STDINT_H": "1",
    "HAVE_STDIO_H": "1", "HAVE_STDLIB_H": "1", "HAVE_STRINGS_H": "1", "HAVE_STRING_H": "1",
    "HAVE_SYS_STAT_H": "1", "HAVE_SYS_TYPES_H": "1", "HAVE_UNISTD_H": "1", "STDC_HEADERS": "1",
    "LT_OBJDIR": '".libs/"', "PACKAGE": '"libffi"', "PACKAGE_BUGREPORT": '"http://github.com/libffi/libffi/issues"',
    "PACKAGE_NAME": '"libffi"', "PACKAGE_STRING": f'"libffi {VERSION}"', "PACKAGE_TARNAME": '"libffi"',
    "PACKAGE_URL": '""', "PACKAGE_VERSION": f'"{VERSION}"', "VERSION": f'"{VERSION}"',
    "SIZEOF_DOUBLE": "8", "SIZEOF_LONG_DOUBLE": "16", "SIZEOF_SIZE_T": "8",
    # deliberately off (see the docstring): static trampolines
    "FFI_EXEC_STATIC_TRAMP": None,
}
EXTRA = """
/* OpalineOS: no SELinux; src/closures.c must not probe for it (statfs is not implemented) */
#define FFI_MMAP_EXEC_SELINUX 0
"""
CFLAGS = [
    "--target=x86_64-unknown-linux-musl", "-std=gnu11", "-O2", "-g0", "-nostdinc",
    "-isystem", os.path.join(SYSROOT, "include"), "-fPIC",   # also linked into lib-dynload .so modules
    "-fno-strict-aliasing", "-ffunction-sections", "-fdata-sections", "-w",
    "-Werror=implicit-function-declaration",
]


def tool(name):
    path = os.path.join(LLVM, name + ".exe")
    if not os.path.isfile(path):
        sys.exit(f"ERROR: {path} not found (install LLVM)")
    return path


def write(path, text):
    if os.path.isfile(path) and open(path, encoding="utf-8").read() == text:
        return
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def fetch_source():
    if os.path.isfile(os.path.join(SRC, ".extracted")):
        return
    archive = os.path.join(WORK, "downloads", f"libffi-{VERSION}.tar.gz")
    if not os.path.isfile(archive):
        os.makedirs(os.path.dirname(archive), exist_ok=True)
        print(f"  downloading {URL}", flush=True)
        urllib.request.urlretrieve(URL, archive)
    with open(archive, "rb") as f:
        digest = hashlib.sha256(f.read()).hexdigest()
    if digest != SHA256:
        sys.exit(f"ERROR: {archive} has SHA-256 {digest}, expected {SHA256}")
    with tarfile.open(archive) as t:
        t.extractall(os.path.dirname(SRC), filter="data")
    write(os.path.join(SRC, ".extracted"), "ok\n")


def configure():
    """GEN/ffi.h, GEN/ffitarget.h and GEN/fficonfig.h, as configure writes them."""
    text = open(os.path.join(SRC, "include", "ffi.h.in"), encoding="utf-8").read()
    text = re.sub(r"@(\w+)@", lambda m: SUBST[m[1]], text)   # KeyError: a substitution this port does not know
    write(os.path.join(GEN, "ffi.h"), text)
    write(os.path.join(GEN, "ffitarget.h"), open(os.path.join(SRC, "src", "x86", "ffitarget.h"), encoding="utf-8").read())
    out = []
    for line in open(os.path.join(SRC, "fficonfig.h.in"), encoding="utf-8"):
        m = re.match(r"#undef (\w+)\s*$", line)
        if m and m[1] != "WORDS_BIGENDIAN":
            value = CONFIG.get(m[1])
            out.append(f"#define {m[1]} {value}" if value else f"/* #undef {m[1]} */")
        else:
            out.append(line.rstrip("\n"))
    write(os.path.join(GEN, "fficonfig.h"), "\n".join(out) + "\n" + EXTRA)


def obj_path(rel):
    return os.path.join(OBJ, rel.replace("/", "_").rsplit(".", 1)[0] + ".o")


def compile_one(rel):
    src, out = os.path.join(SRC, *rel.split("/")), obj_path(rel)
    deps = (src, os.path.join(GEN, "ffi.h"), os.path.join(GEN, "fficonfig.h"), os.path.abspath(__file__))
    if os.path.isfile(out) and os.path.getmtime(out) >= max(os.path.getmtime(d) for d in deps):
        return None
    # Makefile.am AM_CPPFLAGS: the build directory (fficonfig.h, include/ffi.h), include/, src/
    inc = ["-I", GEN, "-I", os.path.join(SRC, "include"), "-I", os.path.join(SRC, "src"),
           "-I", os.path.join(SRC, "src", "x86")]
    r = subprocess.run([tool("clang")] + CFLAGS + inc + ["-c", "-o", out, src], capture_output=True, text=True)
    return f"{rel}:\n{r.stdout}{r.stderr}" if r.returncode else None


def build():
    fetch_source()
    configure()
    os.makedirs(OBJ, exist_ok=True)
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        errors = [e for e in pool.map(compile_one, SOURCES) if e]
    if errors:
        sys.exit("ERROR: libffi compilation failed:\n" + "\n".join(errors[:8]))
    lib = os.path.join(SYSROOT, "lib")
    os.makedirs(lib, exist_ok=True)
    archive = os.path.join(lib, "libffi.a")
    if os.path.isfile(archive):
        os.remove(archive)
    r = subprocess.run([tool("llvm-ar"), "rcs", archive] + [obj_path(s) for s in SOURCES], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"ERROR: llvm-ar libffi.a:\n{r.stdout}{r.stderr}")
    for h in ("ffi.h", "ffitarget.h"):
        shutil.copyfile(os.path.join(GEN, h), os.path.join(SYSROOT, "include", h))
    print(f"  OK: libffi {VERSION} in {os.path.relpath(SYSROOT, ROOT)}", flush=True)


if __name__ == "__main__":
    build()
