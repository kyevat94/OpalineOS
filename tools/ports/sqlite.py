# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The OpalineOS authors
"""Port of SQLite (public domain), the database engine behind Python's sqlite3 module.

Builds the official amalgamation (one sqlite3.c) unmodified as a static library for x86-64 Linux
on musl, with the unix VFS. No configure: OPTIONS below are the compile-time options, and the
HAVE_* values are what SQLite's configure finds on Linux/musl.

    python tools/ports/sqlite.py       # downloads (once), verifies and builds into build/sysroot

Output (build/sysroot): include/{sqlite3.h,sqlite3ext.h}, lib/libsqlite3.a.
When the SHA-256 below was recorded, the archive's SHA3-256
(92281c86e2957f9b9305890f9ac04204caa7b677cc868dc326d942689df28e30) matched the one published on
https://www.sqlite.org/download.html (SQLite publishes SHA3-256 hashes, no signatures).
"""
import hashlib
import os
import shutil
import subprocess
import sys
import urllib.request
import zipfile

VERSION = "3.54.1"
NUMBER = "3540100"           # the amalgamation's file name encodes the version as XYYZZPP
YEAR = "2026"
URL = f"https://www.sqlite.org/{YEAR}/sqlite-amalgamation-{NUMBER}.zip"
SHA256 = "0a9c8e34352dad46006aa82836d5383bff9dc6bc9ce5a60553c05aa30e6ad1f9"

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
WORK = os.path.join(ROOT, "build", "ports")
SRC = os.path.join(WORK, "src", f"sqlite-amalgamation-{NUMBER}")
OBJ = os.path.join(WORK, "obj", f"sqlite-{VERSION}")
SYSROOT = os.path.join(ROOT, "build", "sysroot")
LLVM = r"C:\Program Files\LLVM\bin"

OPTIONS = [
    "-DSQLITE_THREADSAFE=1",            # serialized: Python's sqlite3 may share a connection between threads
    "-DSQLITE_ENABLE_FTS5",             # full-text search
    "-DSQLITE_ENABLE_MATH_FUNCTIONS",   # sqrt(), sin(), ... in SQL
    "-DSQLITE_OMIT_LOAD_EXTENSION",     # no loadable extensions: none is ported, python3-static cannot dlopen
    "-DSQLITE_DQS=0",                   # "x" is always an identifier, never a string literal
    # what configure detects on Linux/musl (all in musl and the kernel):
    "-DHAVE_NANOSLEEP=1", "-DHAVE_USLEEP=1",   # sub-second sleeps: without them busy waits sleep whole seconds
    "-DHAVE_LOCALTIME_R=1", "-DHAVE_GMTIME_R=1",   # thread-safe date functions
    "-DHAVE_FDATASYNC=1", "-DHAVE_STRCHRNUL=1",
]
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


def fetch_source():
    if os.path.isfile(os.path.join(SRC, "sqlite3.c")):
        return
    archive = os.path.join(WORK, "downloads", f"sqlite-amalgamation-{NUMBER}.zip")
    if not os.path.isfile(archive):
        os.makedirs(os.path.dirname(archive), exist_ok=True)
        print(f"  downloading {URL}", flush=True)
        urllib.request.urlretrieve(URL, archive)
    with open(archive, "rb") as f:
        digest = hashlib.sha256(f.read()).hexdigest()
    if digest != SHA256:
        sys.exit(f"ERROR: {archive} has SHA-256 {digest}, expected {SHA256}")
    with zipfile.ZipFile(archive) as z:
        names = z.namelist()
        if any(n.startswith(("/", "\\")) or ".." in n.replace("\\", "/").split("/") for n in names):
            sys.exit(f"ERROR: {archive} has unsafe member names")
        z.extractall(os.path.dirname(SRC))


def build():
    fetch_source()
    src, out = os.path.join(SRC, "sqlite3.c"), os.path.join(OBJ, "sqlite3.o")
    if not (os.path.isfile(out) and os.path.getmtime(out) >= max(os.path.getmtime(src),
                                                                  os.path.getmtime(os.path.abspath(__file__)))):
        os.makedirs(OBJ, exist_ok=True)
        print("  compiling sqlite3.c", flush=True)
        r = subprocess.run([tool("clang")] + CFLAGS + OPTIONS + ["-c", "-o", out, src], capture_output=True, text=True)
        if r.returncode:
            sys.exit(f"ERROR: SQLite compilation failed:\n{r.stdout}{r.stderr}"[:6000])
    lib = os.path.join(SYSROOT, "lib")
    os.makedirs(lib, exist_ok=True)
    archive = os.path.join(lib, "libsqlite3.a")
    if os.path.isfile(archive):
        os.remove(archive)
    r = subprocess.run([tool("llvm-ar"), "rcs", archive, out], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"ERROR: llvm-ar libsqlite3.a:\n{r.stdout}{r.stderr}")
    for h in ("sqlite3.h", "sqlite3ext.h"):
        shutil.copyfile(os.path.join(SRC, h), os.path.join(SYSROOT, "include", h))
    print(f"  OK: SQLite {VERSION} in {os.path.relpath(SYSROOT, ROOT)}", flush=True)


if __name__ == "__main__":
    build()
