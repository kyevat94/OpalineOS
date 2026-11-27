# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The OpalineOS authors
"""Port of zlib (zlib license), the deflate library behind Python's zlib, gzip, zipfile and tarfile.

Builds zlib unmodified as a static library for x86-64 Linux on musl, without its configure script
or make. What configure does on Linux/musl with clang is reproduced here:
  * zconf.h gets "#if 1" for HAVE_UNISTD_H and HAVE_STDARG_H (z_off_t becomes off_t, 64 bits);
  * the sources (Makefile.in OBJZ + OBJG) are compiled with -DHAVE_HIDDEN (internal symbols hidden)
    and GNU C, so musl's default feature set (POSIX + BSD) is visible, as with gcc on Linux.
  musl has no _LFS64_LARGEFILE, so the *64 variants (gzopen64, ...) are not built: off_t is already
  64 bits.

    python tools/ports/zlib.py         # downloads (once), verifies and builds into build/sysroot

Output (build/sysroot): include/{zlib.h,zconf.h}, lib/libz.a.
The tarball is the GitHub release asset of madler/zlib v1.4 (identical to zlib.net's). When the
SHA-256 below was recorded it matched the hash published on https://zlib.net/, and the release's
GPG signature (zlib-1.4.tar.gz.asc) verified as a good signature by Mark Adler's key
5ED4 6A67 21D3 6558 7791 E2AA 783F CD8E 58BC AFBA (fetched from keys.openpgp.org).
"""
import concurrent.futures
import hashlib
import os
import shutil
import subprocess
import sys
import tarfile
import urllib.request

VERSION = "1.4"
URL = f"https://github.com/madler/zlib/releases/download/v{VERSION}/zlib-{VERSION}.tar.gz"
SHA256 = "02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584"

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
WORK = os.path.join(ROOT, "build", "ports")
SRC = os.path.join(WORK, "src", f"zlib-{VERSION}")
OBJ = os.path.join(WORK, "obj", f"zlib-{VERSION}")
SYSROOT = os.path.join(ROOT, "build", "sysroot")
LLVM = r"C:\Program Files\LLVM\bin"

# Makefile.in: OBJZ + OBJG
SOURCES = ["adler32", "crc32", "deflate", "infback", "inffast", "inflate", "inftrees", "trees", "zutil",
           "compress", "uncompr", "gzclose", "gzlib", "gzread", "gzwrite"]
CFLAGS = [
    "--target=x86_64-unknown-linux-musl", "-std=gnu11", "-O2", "-g0", "-nostdinc",
    "-isystem", os.path.join(SYSROOT, "include"), "-fPIC",   # also linked into lib-dynload .so modules
    "-fno-strict-aliasing", "-ffunction-sections", "-fdata-sections", "-w",
    "-Werror=implicit-function-declaration", "-DHAVE_HIDDEN",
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
    archive = os.path.join(WORK, "downloads", f"zlib-{VERSION}.tar.gz")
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


def configure_zconf():
    """zconf.h as configure rewrites it (in the source tree: zlib.h includes it with quotes) on a
    system with unistd.h and stdarg.h."""
    path = os.path.join(SRC, "zconf.h")
    text = open(path, encoding="utf-8").read()
    for macro in ("HAVE_UNISTD_H", "HAVE_STDARG_H"):
        old = f"#if {macro}-0     /* may be set to #if 1 by ./configure */"
        new = f"#if 1     /* {macro}: was set to #if 1 by tools/ports/zlib.py */"
        if new not in text and old not in text:
            sys.exit(f"ERROR: zconf.h of zlib {VERSION} has no '{old}' line")
        text = text.replace(old, new)
    write(path, text)


def compile_one(stem):
    src, out = os.path.join(SRC, stem + ".c"), os.path.join(OBJ, stem + ".o")
    deps = (src, os.path.join(SRC, "zconf.h"), os.path.abspath(__file__))
    if os.path.isfile(out) and os.path.getmtime(out) >= max(os.path.getmtime(d) for d in deps):
        return None
    os.makedirs(OBJ, exist_ok=True)
    cmd = [tool("clang")] + CFLAGS + ["-I", SRC, "-c", "-o", out, src]
    r = subprocess.run(cmd, capture_output=True, text=True)
    return f"{stem}.c:\n{r.stdout}{r.stderr}" if r.returncode else None


def build():
    fetch_source()
    configure_zconf()
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        errors = [e for e in pool.map(compile_one, SOURCES) if e]
    if errors:
        sys.exit("ERROR: zlib compilation failed:\n" + "\n".join(errors[:8]))
    lib = os.path.join(SYSROOT, "lib")
    os.makedirs(lib, exist_ok=True)
    archive = os.path.join(lib, "libz.a")
    if os.path.isfile(archive):
        os.remove(archive)
    r = subprocess.run([tool("llvm-ar"), "rcs", archive] + [os.path.join(OBJ, s + ".o") for s in SOURCES],
                       capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"ERROR: llvm-ar libz.a:\n{r.stdout}{r.stderr}")
    inc = os.path.join(SYSROOT, "include")
    shutil.copyfile(os.path.join(SRC, "zlib.h"), os.path.join(inc, "zlib.h"))
    shutil.copyfile(os.path.join(SRC, "zconf.h"), os.path.join(inc, "zconf.h"))
    print(f"  OK: zlib {VERSION} in {os.path.relpath(SYSROOT, ROOT)}", flush=True)


if __name__ == "__main__":
    build()
