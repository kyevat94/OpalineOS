# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The OpalineOS authors
"""Port of CPython (PSF license), the Python of OpalineOS.

Builds a static `python3` for x86-64 Linux on musl (build/sysroot), without autoconf or make:
  * the source lists come from CPython's own Makefile.pre.in and Modules/Setup*.in;
  * pyconfig.h is written here: every HAVE_<HEADER>_H / HAVE_<FUNCTION> of pyconfig.h.in is
    answered from what musl provides (the header exists in build/sysroot/include, the function
    is defined in libc.a), plus a fixed table of the values configure finds on x86-64 Linux/musl;
  * generated sources (frozen modules, Modules/config.c) are produced with the host Python,
    which must be the same version (frozen code objects and .pyc files are version-specific).

    python tools/ports/cpython.py      # downloads (once), verifies and builds build/cpython/python3

The tarball's SHA-256 matched the digest in the release's sigstore bundle
(Python-3.14.7.tar.xz.sigstore, signed by hugo@python.org through GitHub OAuth) and the
Rekor transparency log entry 2345042428 when it was recorded; the signature itself was not
checked with a sigstore client.
"""
import concurrent.futures
import hashlib
import os
import re
import subprocess
import sys
import tarfile
import urllib.request

VERSION = "3.14.7"
SHORT = "3.14"
URL = f"https://www.python.org/ftp/python/{VERSION}/Python-{VERSION}.tar.xz"
SHA256 = "3b48dac8fb59f62eaa67ac83c1eb12bda1b7a08406dd286e252c11a66be27f81"

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PORT = os.path.join(ROOT, "ports", "cpython")
WORK = os.path.join(ROOT, "build", "ports")
SRC = os.path.join(WORK, "src", f"Python-{VERSION}")
OBJ = os.path.join(WORK, "obj", f"Python-{VERSION}")
GEN = os.path.join(OBJ, "gen")
SYSROOT = os.path.join(ROOT, "build", "sysroot")
OUT = os.path.join(ROOT, "build", "cpython")
PYTHON = os.path.join(OUT, "python3")
LLVM = r"C:\Program Files\LLVM\bin"
PREFIX = "/system"
MULTIARCH = "x86_64-linux-musl"

# Built-in modules (Modules/Setup.bootstrap.in has the ones the core needs; these come from
# Setup.stdlib.in). Each needs only libc, except zlib, _sqlite3 and _ctypes (tools/ports/zlib.py,
# sqlite.py, libffi.py).
MODULES = [
    "array", "_asyncio", "_bisect", "_csv", "_heapq", "_json", "_lsprof", "_pickle", "_queue", "_random",
    "_struct", "_interpreters", "_interpchannels", "_interpqueues", "_zoneinfo", "math", "cmath",
    "_statistics", "binascii", "_md5", "_sha1", "_sha2", "_sha3", "_blake2", "_hmac",
    "_codecs_cn", "_codecs_hk", "_codecs_iso2022", "_codecs_jp", "_codecs_kr", "_codecs_tw",
    "_multibytecodec", "unicodedata", "fcntl", "grp", "mmap", "_posixsubprocess", "resource", "select",
    "_socket", "syslog", "termios", "_posixshmem", "_multiprocessing", "_decimal", "pyexpat", "_elementtree",
    "zlib", "_sqlite3", "_ctypes",
]
# modules whose sources include the HACL* hash library
HACL_MODULES = ("_md5", "_sha1", "_sha2", "_sha3", "_blake2", "_hmac")
# bundled libraries (Makefile.pre.in LIBMPDEC_OBJS / LIBEXPAT_OBJS): the flags of the modules that use
# them and of their own sources (configure's LIBMPDEC_CFLAGS for x86-64 with GCC-style asm: CONFIG_64 + ASM)
MPDEC_FLAGS = ["-I", "Modules/_decimal/libmpdec", "-DCONFIG_64=1", "-DASM=1"]
EXPAT_FLAGS = ["-I", "Modules/expat"]
BUNDLED = {
    "_decimal": (MPDEC_FLAGS, "LIBMPDEC_OBJS"),
    "pyexpat": (EXPAT_FLAGS, "LIBEXPAT_OBJS"),
    "_elementtree": (EXPAT_FLAGS, None),
}
# configure's other per-module flags (MODULE_<NAME>_CFLAGS), which Setup.stdlib.in leaves to the Makefile
MODULE_FLAGS = {
    "binascii": ["-DUSE_ZLIB_CRC32"],                # BINASCII_CFLAGS: crc32 from zlib
    "_sqlite3": ["-I", "Modules/_sqlite"],           # LIBSQLITE3_CFLAGS
}
# static libraries of tools/ports linked before libc.a
PORT_LIBS = ["libz.a", "libsqlite3.a", "libffi.a"]

CFLAGS = [
    "--target=x86_64-unknown-linux-musl", "-std=c11", "-O2", "-g0", "-nostdinc",
    "-isystem", os.path.join(SYSROOT, "include"), "-fno-pic", "-fno-pie",
    "-fno-strict-aliasing", "-fwrapv", "-ffunction-sections", "-fdata-sections", "-w",
    "-Werror=implicit-function-declaration",
    # clang's own headers (cpuid.h, immintrin.h) after musl's, which take precedence
    "-idirafter", os.path.join(subprocess.run([os.path.join(LLVM, "clang.exe"), "-print-resource-dir"],
                                              capture_output=True, text=True).stdout.strip(), "include"),
]

# pyconfig.h answers that are not "does musl have this header/function" (configure on x86-64 Linux/musl)
VALUES = {
    "_GNU_SOURCE": "1", "_POSIX_C_SOURCE": "200809L", "_XOPEN_SOURCE": "700", "_XOPEN_SOURCE_EXTENDED": "1",
    "__BSD_VISIBLE": "1", "_DARWIN_C_SOURCE": "1", "_NETBSD_SOURCE": "1", "_FILE_OFFSET_BITS": "64",
    "_LARGEFILE_SOURCE": "1", "STDC_HEADERS": "1",
    "SIZEOF_DOUBLE": "8", "SIZEOF_FLOAT": "4", "SIZEOF_FPOS_T": "16", "SIZEOF_INT": "4", "SIZEOF_LONG": "8",
    "SIZEOF_LONG_DOUBLE": "16", "SIZEOF_LONG_LONG": "8", "SIZEOF_OFF_T": "8", "SIZEOF_PID_T": "4",
    "SIZEOF_PTHREAD_KEY_T": "4", "SIZEOF_PTHREAD_T": "8", "SIZEOF_SHORT": "2", "SIZEOF_SIZE_T": "8",
    "SIZEOF_TIME_T": "8", "SIZEOF_UINTPTR_T": "8", "SIZEOF_VOID_P": "8", "SIZEOF_WCHAR_T": "4",
    "SIZEOF__BOOL": "1", "ALIGNOF_LONG": "8", "ALIGNOF_MAX_ALIGN_T": "16", "ALIGNOF_SIZE_T": "8",
    "DOUBLE_IS_LITTLE_ENDIAN_IEEE754": "1", "VA_LIST_IS_ARRAY": "1", "ENABLE_IPV6": "1",
    "WITH_DOC_STRINGS": "1", "WITH_PYMALLOC": "1", "WITH_DECIMAL_CONTEXTVAR": "1", "PY_SSL_DEFAULT_CIPHERS": "1",
    "PTHREAD_KEY_T_IS_COMPATIBLE_WITH_INT": "1", "PY_SQLITE_HAVE_SERIALIZE": "1", "MAJOR_IN_SYSMACROS": "1",
    "HAVE_GCC_ASM_FOR_X64": "1", "HAVE_GCC_ASM_FOR_X87": "1", "HAVE_GCC_UINT128_T": "1",
    "HAVE_BUILTIN_ATOMIC": "1", "HAVE_COMPUTED_GOTOS": "1", "HAVE_DIRENT_D_TYPE": "1",
    "HAVE_STRUCT_STAT_ST_BLKSIZE": "1", "HAVE_STRUCT_STAT_ST_BLOCKS": "1", "HAVE_STRUCT_STAT_ST_RDEV": "1",
    "HAVE_STRUCT_TM_TM_ZONE": "1", "HAVE_TM_ZONE": "1", "HAVE_STAT_TV_NSEC": "1", "HAVE_ADDRINFO": "1",
    "HAVE_SOCKADDR_STORAGE": "1", "HAVE_STRUCT_PASSWD_PW_GECOS": "1", "HAVE_STRUCT_PASSWD_PW_PASSWD": "1",
    "HAVE_SIGINFO_T_SI_BAND": "1", "HAVE_DEVICE_MACROS": "1", "HAVE_MAKEDEV": "1", "HAVE_WORKING_TZSET": "1",
    "HAVE_GETHOSTBYNAME_R_6_ARG": "1", "HAVE_PROTOTYPES": "1",
    "HAVE_DECL_RTLD_LAZY": "1", "HAVE_DECL_RTLD_NOW": "1", "HAVE_DECL_RTLD_GLOBAL": "1",
    "HAVE_DECL_RTLD_LOCAL": "1", "HAVE_DECL_RTLD_NODELETE": "1", "HAVE_DECL_RTLD_NOLOAD": "1",
    "HAVE_DECL_RTLD_DEEPBIND": None, "HAVE_DECL_RTLD_MEMBER": None, "HAVE_CLOCK_T": "1",
    "HAVE_SSIZE_T": "1", "HAVE_LIBDL": None, "HAVE_LIBM": "1", "HAVE_STDLIB_H": "1",
    # deliberately off: no dynamic loading yet (stage E7.4), no mimalloc (pymalloc instead), no
    # epoll/ptys in the kernel yet, no perf trampoline, no stdatomic.h (clang's builtins are used)
    "HAVE_DYNAMIC_LOADING": None, "WITH_MIMALLOC": None, "HAVE_EPOLL": None, "HAVE_EPOLL_CREATE1": None,
    "HAVE_DEV_PTMX": None, "HAVE_DEV_PTC": None, "PY_HAVE_PERF_TRAMPOLINE": None, "HAVE_STD_ATOMIC": None,
    "HAVE_EXECINFO_H": None, "HAVE_BACKTRACE": None, "HAVE_DLADDR": None, "HAVE_DLADDR1": None,
    "HAVE_LINK_H": None, "HAVE_DLOPEN": None, "HAVE_GETRANDOM_SYSCALL": None, "_PYTHONFRAMEWORK": "\"\"",
    "HAVE_LARGEFILE_SUPPORT": None, "Py_ENABLE_SHARED": None, "Py_GIL_DISABLED": None,
    # zlib has inflateCopy; SQLite has sqlite3_serialize but no extension loading (no dlopen yet)
    "HAVE_ZLIB_COPY": "1", "PY_SQLITE_ENABLE_LOAD_EXTENSION": None,
    # libffi 3.8 has all three (so _ctypes uses ffi_closure_alloc, not Modules/_ctypes/malloc_closure.c)
    "HAVE_FFI_PREP_CIF_VAR": "1", "HAVE_FFI_PREP_CLOSURE_LOC": "1", "HAVE_FFI_CLOSURE_ALLOC": "1",
}
EXTRA = """
/* OpalineOS: musl's default thread stack (128 KiB) is too small for CPython's recursion limit */
#define THREAD_STACK_SIZE 0x100000
"""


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


def check_host():
    if sys.version_info[:3] != tuple(map(int, VERSION.split("."))):
        sys.exit(f"ERROR: building CPython {VERSION} needs the host Python {VERSION} (this is {sys.version.split()[0]})")


def fetch_source():
    if os.path.isfile(os.path.join(SRC, ".extracted")):
        return
    archive = os.path.join(WORK, "downloads", f"Python-{VERSION}.tar.xz")
    if not os.path.isfile(archive):
        os.makedirs(os.path.dirname(archive), exist_ok=True)
        print(f"  downloading {URL}", flush=True)
        urllib.request.urlretrieve(URL, archive)
    with open(archive, "rb") as f:
        digest = hashlib.sha256(f.read()).hexdigest()
    if digest != SHA256:
        sys.exit(f"ERROR: {archive} has SHA-256 {digest}, expected {SHA256}")
    print(f"  extracting {os.path.basename(archive)}", flush=True)
    with tarfile.open(archive) as t:
        t.extractall(os.path.dirname(SRC), filter="data")
    patches = os.path.join(PORT, "patches")
    for patch in sorted(os.listdir(patches)) if os.path.isdir(patches) else []:
        print(f"  applying {patch}", flush=True)
        with open(os.path.join(patches, patch), "rb") as f:
            r = subprocess.run(["patch", "-p1", "--batch", "--forward"], cwd=SRC, stdin=f, capture_output=True)
        if r.returncode:
            sys.exit(f"ERROR: patch {patch} failed:\n{r.stdout.decode()}{r.stderr.decode()}")
    write(os.path.join(SRC, ".extracted"), "ok\n")


# ---- pyconfig.h ------------------------------------------------------------------------

def musl_symbols():
    r = subprocess.run([tool("llvm-nm"), "--defined-only", "-g", os.path.join(SYSROOT, "lib", "libc.a")],
                       capture_output=True, text=True)
    return {line.split()[-1] for line in r.stdout.splitlines() if len(line.split()) == 3}


def gen_pyconfig():
    syms = musl_symbols()
    inc = os.path.join(SYSROOT, "include")
    out = []
    for line in open(os.path.join(SRC, "pyconfig.h.in"), encoding="utf-8"):
        m = re.match(r"#\s*undef (\w+)", line)
        if not m:
            out.append(line.rstrip("\n"))
            continue
        name, value = m[1], None
        if name in VALUES:
            value = VALUES[name]
        elif name.startswith("HAVE_") and name.endswith("_H"):
            header = name[5:-2].lower()
            for cand in (header.replace("_", "/"), header, header.replace("_", "/", 1)):
                if os.path.isfile(os.path.join(inc, *(cand + ".h").split("/"))):
                    value = "1"
                    break
        elif name.startswith("HAVE_") and name[5:].lower() in syms:
            value = "1"
        out.append(f"#define {name} {value}" if value else f"/* #undef {name} */")
    write(os.path.join(GEN, "pyconfig.h"), "\n".join(out) + "\n" + EXTRA)


# ---- generated sources -------------------------------------------------------------------

def make_vars():
    """The variable assignments of Makefile.pre.in (continuation lines joined)."""
    text = open(os.path.join(SRC, "Makefile.pre.in"), encoding="utf-8").read().replace("\\\n", " ")
    return {m[1]: m[2] for m in re.finditer(r"^([A-Z_0-9]+)\s*=\s*(.*)$", text, re.M)}


def expand(mvars, value):
    words = []
    for w in value.split():
        m = re.fullmatch(r"\$\((\w+)\)", w)
        if m:
            words += expand(mvars, mvars.get(m[1], ""))
        elif "@" not in w and "$" not in w:
            words.append(w)
    return words


def freeze(mvars):
    script = os.path.join(SRC, "Programs", "_freeze_module.py")
    pairs = list(zip(expand(mvars, mvars["FROZEN_FILES_IN"]), expand(mvars, mvars["FROZEN_FILES_OUT"])))
    pairs.append(("Modules/getpath.py", "Python/frozen_modules/getpath.h"))
    for src, dst in pairs:
        name = os.path.basename(dst)[:-2]
        name = "frozen_only" if src.endswith("flag.py") else name
        out = os.path.join(SRC, dst)
        if os.path.isfile(out) and os.path.getmtime(out) >= os.path.getmtime(os.path.join(SRC, src)):
            continue
        r = subprocess.run([sys.executable, "-I", script, name, os.path.join(SRC, src), out], capture_output=True, text=True)
        if r.returncode:
            sys.exit(f"ERROR: freezing {src}:\n{r.stderr}")


def setup_modules():
    """name -> source files (relative to Modules/) from Setup.bootstrap.in and Setup.stdlib.in."""
    mods = {}
    for f in ("Setup.bootstrap.in", "Setup.stdlib.in"):
        for line in open(os.path.join(SRC, "Modules", f), encoding="utf-8"):
            line = re.sub(r"@\w+@", "", line.split("#")[0]).strip()
            if line and not line.startswith("*"):
                name, *srcs = line.split()
                mods[name] = srcs
    return mods


def gen_config_c(names):
    text = open(os.path.join(SRC, "Modules", "config.c.in"), encoding="utf-8").read()
    decl = "".join(f"extern PyObject* PyInit_{n}(void);\n" for n in names)
    table = "".join(f'    {{"{n}", PyInit_{n}}},\n' for n in names)
    text = text.replace("/* -- ADDMODULE MARKER 1 -- */", decl + "/* -- ADDMODULE MARKER 1 -- */")
    text = text.replace("/* -- ADDMODULE MARKER 2 -- */", table + "/* -- ADDMODULE MARKER 2 -- */")
    write(os.path.join(GEN, "config.c"), text)


# ---- compile and link --------------------------------------------------------------------

def compile_one(job):
    src, out, extra = job
    if os.path.isfile(out) and os.path.getmtime(out) >= max(os.path.getmtime(src), os.path.getmtime(os.path.join(GEN, "pyconfig.h"))):
        return None
    os.makedirs(os.path.dirname(out), exist_ok=True)
    inc = ["-I", GEN, "-I", SRC, "-I", os.path.join(SRC, "Include"), "-I", os.path.join(SRC, "Include", "internal"),
           "-I", os.path.join(SRC, "Include", "internal", "mimalloc")]
    r = subprocess.run([tool("clang")] + CFLAGS + inc + extra + ["-c", "-o", out, src], capture_output=True, text=True)
    return f"{os.path.relpath(src, SRC)}:\n{r.stdout}{r.stderr}" if r.returncode else None


def jobs_list(mvars):
    core = ["Modules/getbuildinfo.o", "Modules/getpath.o", "Python/frozen.o", "Programs/python.o"]
    for var in ("PARSER_OBJS", "OBJECT_OBJS", "PYTHON_OBJS", "MODULE_OBJS"):
        core += expand(mvars, mvars[var])
    core = [o.replace("Python/$(DYNLOADFILE)", "") for o in core]
    core.append("Python/dynload_stub.o")
    defs = {
        "Modules/getpath.o": [f'-DPYTHONPATH=""', f'-DPREFIX="{PREFIX}"', f'-DEXEC_PREFIX="{PREFIX}"',
                              f'-DVERSION="{SHORT}"', '-DVPATH=""', '-DPLATLIBDIR="lib"', '-DPYTHONFRAMEWORK=""'],
        "Python/sysmodule.o": ['-DABIFLAGS=""', f'-DMULTIARCH="{MULTIARCH}"'],
        "Python/getplatform.o": ['-DPLATFORM="linux"'],
        "Modules/getbuildinfo.o": ['-DGITVERSION=""', '-DGITTAG=""', '-DGITBRANCH=""'],
    }
    jobs = []
    for o in dict.fromkeys(core):
        if not o or o == "Modules/config.o":
            continue
        src = os.path.join(SRC, o[:-2] + ".c")
        jobs.append((src, os.path.join(OBJ, o), ["-DPy_BUILD_CORE"] + defs.get(o, [])))
    jobs.append((os.path.join(GEN, "config.c"), os.path.join(OBJ, "Modules", "config.o"), ["-DPy_BUILD_CORE"]))

    setup = setup_modules()
    boot = [l.split()[0] for l in open(os.path.join(SRC, "Modules", "Setup.bootstrap.in"), encoding="utf-8")
            if l.strip() and l[0] not in "#*"]
    boot = [re.sub(r"@\w+@", "", b) for b in boot]
    names = boot + [m for m in MODULES if m in setup and m not in boot]
    hacl = ["-I", os.path.join(SRC, "Modules", "_hacl"), "-I", os.path.join(SRC, "Modules", "_hacl", "include"),
            "-D_BSD_SOURCE", "-D_DEFAULT_SOURCE"]
    need_hacl = False
    for name in names:
        flags, lib = BUNDLED.get(name, ([], None))
        flags = [os.path.join(SRC, f) if f.startswith("Modules/") else f for f in flags]
        extra = ["-DPy_BUILD_CORE_BUILTIN"] + (hacl if name in HACL_MODULES else []) + flags + [
            os.path.join(SRC, f) if f.startswith("Modules/") else f for f in MODULE_FLAGS.get(name, [])]
        need_hacl |= name in HACL_MODULES
        for s in setup[name]:
            jobs.append((os.path.join(SRC, "Modules", s), os.path.join(OBJ, "Modules", s[:-2] + ".o"), extra))
        for o in expand(mvars, mvars[lib]) if lib else []:
            jobs.append((os.path.join(SRC, o[:-2] + ".c"), os.path.join(OBJ, o), ["-DPy_BUILD_CORE_BUILTIN"] + flags))
    if need_hacl:
        hdir = os.path.join(SRC, "Modules", "_hacl")
        for f in sorted(os.listdir(hdir)):
            if f.endswith(".c") and "Simd" not in f:
                jobs.append((os.path.join(hdir, f), os.path.join(OBJ, "Modules", "_hacl", f[:-2] + ".o"), hacl))
    jobs = [j for j in dict((j[1], j) for j in jobs).values()]
    return names, jobs


def build():
    check_host()
    fetch_source()
    gen_pyconfig()
    mvars = make_vars()
    freeze(mvars)
    names, jobs = jobs_list(mvars)
    missing = [m for m in MODULES if m not in names]
    gen_config_c(names)
    print(f"  compiling {len(jobs)} objects ({len(names)} built-in modules)", flush=True)
    errors = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        errors = [e for e in pool.map(compile_one, jobs) if e]
    if errors:
        sys.exit("ERROR: CPython compilation failed:\n" + "\n".join(errors[:8]))
    lib = os.path.join(SYSROOT, "lib")
    os.makedirs(OUT, exist_ok=True)
    rsp = os.path.join(OBJ, "python.rsp")
    write(rsp, "\n".join(j[1].replace("\\", "/") for j in jobs) + "\n")
    cmd = [tool("ld.lld"), "-nostdlib", "-no-pie", "-static", "-z", "max-page-size=4096", "-z", "noexecstack",
           "--gc-sections", "-o", PYTHON, os.path.join(lib, "crt1.o"), os.path.join(lib, "crti.o"), "@" + rsp,
           *[os.path.join(lib, l) for l in PORT_LIBS],
           os.path.join(lib, "libc.a"), os.path.join(lib, "libopaline_rt.a"), os.path.join(lib, "crtn.o")]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"ERROR: linking python3 failed:\n{r.stdout}{r.stderr}"[:6000])
    print(f"  OK: {os.path.relpath(PYTHON, ROOT)} ({os.path.getsize(PYTHON) // 1024} KiB)"
          + (f"; not in this CPython: {missing}" if missing else ""), flush=True)


# ---- the standard library ------------------------------------------------------------------

# Parts of Lib/ that are not installed: the test suite (stage E7.5 adds what it needs), the Tk GUI
# (no Tcl/Tk), ctypes (its C half, _ctypes, is built in, but the package cannot be imported by a
# static python3: ctypes/__init__.py runs `pythonapi = PyDLL(None)`, and musl's static dlopen()
# always fails, so `import ctypes` would raise OSError rather than ImportError; it is installed
# when python3 can dlopen, stage E7.4), ensurepip (bundled wheels) and the Windows launchers of venv.
LIB_EXCLUDE = {"test", "idlelib", "tkinter", "turtledemo", "turtle.py", "ctypes", "ensurepip",
               "__pycache__", os.path.join("venv", "scripts", "nt")}
LIB_DEST = os.path.join(OUT, "lib", f"python{SHORT}")


def install_stdlib():
    """build/cpython/lib/python3.14: Lib/ as .py files plus .pyc compiled by the host Python, with
    unchecked-hash invalidation (the pyc is used as is: file times on the OpalineOS disk do not matter)."""
    import compileall
    import py_compile
    import shutil
    stamp = os.path.join(LIB_DEST, ".installed")
    stamp_text = f"{VERSION}\nexcluded: {sorted(LIB_EXCLUDE)}\n"    # a changed exclusion list reinstalls
    if os.path.isfile(stamp) and open(stamp).read() == stamp_text:
        return
    if os.path.isdir(LIB_DEST):
        shutil.rmtree(LIB_DEST)
    lib = os.path.join(SRC, "Lib")

    def ignore(folder, names):
        rel = os.path.relpath(folder, lib)
        return [n for n in names if n in LIB_EXCLUDE or os.path.normpath(os.path.join(rel, n)) in LIB_EXCLUDE]
    shutil.copytree(lib, LIB_DEST, ignore=ignore)
    os.makedirs(os.path.join(LIB_DEST, "lib-dynload"), exist_ok=True)   # getpath's exec_prefix landmark
    ok = compileall.compile_dir(LIB_DEST, quiet=2, ddir=f"{PREFIX}/lib/python{SHORT}", workers=os.cpu_count() or 4,
                                invalidation_mode=py_compile.PycInvalidationMode.UNCHECKED_HASH)
    if not ok:
        sys.exit("ERROR: compiling the standard library failed")
    write(stamp, stamp_text)


# sysconfig (Lib/sysconfig/__init__.py) imports _sysconfigdata_{abiflags}_{platform}_{multiarch} from the
# standard library; `make` writes it from the Makefile and pyconfig.h (Lib/sysconfig/__main__.py,
# _generate_posix_vars). Here: every pyconfig.h value plus the Makefile variables that describe the
# installation. The compiler is the cross compiler of tools/ports (OpalineOS has none of its own yet).
SYSCONFIGDATA = f"_sysconfigdata__linux_{MULTIARCH}"


def gen_sysconfigdata():
    import py_compile
    import pprint
    import sysconfig
    with open(os.path.join(GEN, "pyconfig.h"), encoding="utf-8") as f:
        config = sysconfig.parse_config_h(f)
    lib, libdest = f"{PREFIX}/lib", f"{PREFIX}/lib/python{SHORT}"
    cflags = "-O2 -fno-strict-aliasing -fwrapv -std=c11"
    soabi = f"cpython-{SHORT.replace('.', '')}-{MULTIARCH}"
    make = {
        "prefix": PREFIX, "exec_prefix": PREFIX, "host_prefix": PREFIX, "host_exec_prefix": PREFIX,
        "BINDIR": f"{PREFIX}/bin", "LIBDIR": lib, "LIBDEST": libdest, "BINLIBDEST": libdest,
        "LIBPL": f"{libdest}/config-{SHORT}-{MULTIARCH}", "DESTSHARED": f"{libdest}/lib-dynload",
        "INCLUDEDIR": f"{PREFIX}/include", "INCLUDEPY": f"{PREFIX}/include/python{SHORT}",
        "CONFINCLUDEPY": f"{PREFIX}/include/python{SHORT}", "MANDIR": f"{PREFIX}/share/man",
        "DATAROOTDIR": f"{PREFIX}/share", "PLATLIBDIR": "lib", "TZPATH": "",
        "VERSION": SHORT, "ABIFLAGS": "", "LDVERSION": SHORT, "MACHDEP": "linux", "MULTIARCH": MULTIARCH,
        "HOST_GNU_TYPE": "x86_64-pc-linux-musl", "BUILD_GNU_TYPE": "x86_64-pc-linux-musl",
        "SOABI": soabi, "EXT_SUFFIX": f".{soabi}.so", "SHLIB_SUFFIX": ".so",
        "CC": "clang --target=x86_64-unknown-linux-musl", "CXX": "clang++ --target=x86_64-unknown-linux-musl",
        "AR": "llvm-ar", "ARFLAGS": "rcs", "LD": "ld.lld", "LINKCC": "clang --target=x86_64-unknown-linux-musl",
        "LDSHARED": "clang --target=x86_64-unknown-linux-musl -shared", "BLDSHARED": "clang --target=x86_64-unknown-linux-musl -shared",
        "CCSHARED": "-fPIC", "OPT": "-DNDEBUG -O2", "CFLAGS": cflags, "BASECFLAGS": "-fno-strict-aliasing -fwrapv",
        "CONFIGURE_CFLAGS": "", "CPPFLAGS": "", "CONFIGURE_CPPFLAGS": "", "PY_CFLAGS": cflags,
        "PY_CORE_CFLAGS": cflags + " -DPy_BUILD_CORE", "LDFLAGS": "-static", "CONFIGURE_LDFLAGS": "",
        "PY_LDFLAGS": "-static", "LIBS": "", "LIBM": "", "LIBC": "", "SYSLIBS": "", "MODLIBS": "",
        "LIBRARY": "", "LDLIBRARY": "", "INSTSONAME": "", "Py_ENABLE_SHARED": 0, "Py_DEBUG": 0,
        "Py_GIL_DISABLED": 0, "Py_TRACE_REFS": 0, "WITH_PYMALLOC": 1, "EXE": "", "BUILDEXE": "",
        "CONFIG_ARGS": "(tools/ports/cpython.py: no configure)", "srcdir": libdest,
    }
    text = ("# system configuration generated and used by the sysconfig module\n"
            "# (OpalineOS: written by tools/ports/cpython.py)\n"
            "build_time_vars = " + pprint.pformat(config | make, width=100) + "\n")
    path = os.path.join(LIB_DEST, SYSCONFIGDATA + ".py")
    write(path, text)
    py_compile.compile(path, dfile=f"{PREFIX}/lib/python{SHORT}/{SYSCONFIGDATA}.py", doraise=True,
                       invalidation_mode=py_compile.PycInvalidationMode.UNCHECKED_HASH)


if __name__ == "__main__":
    build()
    install_stdlib()
    gen_sysconfigdata()
