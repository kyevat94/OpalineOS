# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The OpalineOS authors
"""Builds OpalineOS.

    python tools/build.py           # compile and create build/opaline.img
    python tools/build.py --clean   # delete build/ first

Outputs (in build/):
    gen/keymaps.c   the keyboard layouts of assets/keymaps as the kernel's tables (tools/gen_keymaps.py)
    BOOTX64.EFI     the UEFI bootloader
    user/*.elf      user programs (the minimal user/lib library)
    sysroot/        musl, the C library (tools/ports/musl.py; downloaded once), plus zlib, SQLite
                    and libffi as static libraries (tools/ports/zlib.py, sqlite.py, libffi.py;
                    downloaded once)
    cpython/        python3 (dynamic, on musl), libpython3.14.so, lib-dynload/ (the extension modules),
                    python3-static, lib/python3.14 (the standard library with .pyc files) and
                    include/python3.14 (the C API headers) (tools/ports/cpython.py; downloaded once)
    python-ext/     the objects of the C extensions of tests/python/ext
    programs/*      system programs on musl: programs/<name>/*.c becomes <name> (static; the
                    shell is programs/sh)
    posix/*         C programs built against musl: tests/posix/<name>.c becomes <name> (dynamic,
                    through /lib/ld-musl-x86_64.so.1) and <name>-static
    root/           the tree copied into the EFS3 root partition: rootfs/ plus the programs
                    (/apps/<name>, the shell as /system/bin/sh, the C library as /lib/...,
                    Python as /system/bin/python3[-static], /system/lib/libpython3.14.so,
                    /system/lib/python3.14 and /system/include/python3.14, tests/python/ as
                    /system/tests/python and its C extensions in
                    /system/lib/python3.14/site-packages)
    KERNEL.ELF      the kernel
    opaline.img     raw GPT disk image (512 MiB) with the EFI System Partition
    opaline.vmdk    VirtualBox descriptor pointing at opaline.img (rewritten only when the size changes)

Other tools import make_image() to build image variants (e.g. with a test command line).
"""
import argparse
import importlib.util
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
TOOLS = os.path.join(ROOT, "tools")
IMAGE = os.path.join(BUILD, "opaline.img")
VMDK = os.path.join(BUILD, "opaline.vmdk")
BOOTLOADER = os.path.join(BUILD, "BOOTX64.EFI")
KERNEL = os.path.join(BUILD, "KERNEL.ELF")
FONT = os.path.join(ROOT, "assets", "fonts", "console.fnt")
KEYMAPS_C = os.path.join(BUILD, "gen", "keymaps.c")   # the keyboard layouts as C tables (tools/gen_keymaps.py)
USER_BUILD = os.path.join(BUILD, "user")
ROOT_TREE = os.path.join(BUILD, "root")
ROOTFS_SRC = os.path.join(ROOT, "rootfs")
SYSTEM_PROGRAMS = {"sh": "system/bin/sh", "env": "system/bin/env"}   # everything else goes to /apps/<name>
PROGRAMS_SRC = os.path.join(ROOT, "programs")
PROGRAMS_BUILD = os.path.join(BUILD, "programs")
POSIX_SRC = os.path.join(ROOT, "tests", "posix")
POSIX_BUILD = os.path.join(BUILD, "posix")
PYTHON_TESTS_SRC = os.path.join(ROOT, "tests", "python")
PYTHON_EXT_BUILD = os.path.join(BUILD, "python-ext")
SYSROOT = os.path.join(BUILD, "sysroot")
LDSO = "/lib/ld-musl-x86_64.so.1"

sys.path.insert(0, os.path.join(TOOLS, "ports"))
sys.path.insert(0, TOOLS)
import gen_keymaps  # noqa: E402  (tools/gen_keymaps.py)
import musl  # noqa: E402  (tools/ports/musl.py)
import cpython  # noqa: E402  (tools/ports/cpython.py)


def load_port(name):
    """tools/ports/<name>.py by path: `import zlib` would give Python's own (built-in) zlib module."""
    spec = importlib.util.spec_from_file_location(f"port_{name}", os.path.join(TOOLS, "ports", name + ".py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


zlib_port = load_port("zlib")      # tools/ports/zlib.py
sqlite_port = load_port("sqlite")  # tools/ports/sqlite.py
libffi_port = load_port("libffi")  # tools/ports/libffi.py

LLVM_DIRS = [r"C:\Program Files\LLVM\bin"]
NASM_DIRS = [r"C:\Program Files\NASM", os.path.join(os.environ.get("LOCALAPPDATA", ""), "bin", "NASM")]

WARNINGS = ["-Wall", "-Wextra", "-Werror"]

USER_CFLAGS = [
    "--target=x86_64-unknown-elf", "-std=c11", "-O2", "-g0",
    "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-fno-pic", "-fno-pie",
    "-fno-omit-frame-pointer",
    "-I", os.path.join(ROOT, "user", "include"),
] + WARNINGS

EFI_CFLAGS = [
    "--target=x86_64-unknown-windows", "-std=c11", "-O2",
    "-ffreestanding", "-fno-stack-protector", "-fshort-wchar", "-fno-builtin",
    "-mno-red-zone", "-mno-stack-arg-probe", "-mgeneral-regs-only",
] + WARNINGS

KERNEL_CFLAGS = [
    "--target=x86_64-unknown-elf", "-std=c11", "-O2", "-g0",
    "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-fno-pic", "-fno-pie",
    "-mcmodel=kernel", "-mno-red-zone", "-mgeneral-regs-only",
    "-fno-omit-frame-pointer", "-mno-omit-leaf-frame-pointer",
    "-I", os.path.join(ROOT, "kernel", "include"), "-I", ROOT,
] + WARNINGS


def tool(name, dirs):
    """Finds a tool on PATH or in the usual install folders."""
    found = shutil.which(name)
    if found:
        return found
    for d in dirs:
        cand = os.path.join(d, name + ".exe")
        if os.path.isfile(cand):
            return cand
    sys.exit(f"ERROR: '{name}' not found. Install it (see README.md).")


def run(cmd, quiet=False):
    if not quiet:
        shown = [os.path.basename(cmd[0])] + [os.path.relpath(c, ROOT) if os.path.isabs(c) else c for c in cmd[1:]]
        print("  " + " ".join(shown), flush=True)
    result = subprocess.run(cmd)
    if result.returncode != 0:
        sys.exit(f"ERROR: command failed ({result.returncode})")


def sources(folder, ext):
    out = []
    for dirpath, _, files in os.walk(folder):
        out += [os.path.join(dirpath, f) for f in files if f.endswith(ext)]
    return sorted(out)


def obj_path(src, kind):
    rel = os.path.relpath(src, ROOT).replace(os.sep, "_").replace(".", "_")
    return os.path.join(BUILD, "obj", kind, rel + ".o")


def build_bootloader():
    clang = tool("clang", LLVM_DIRS)
    lld_link = tool("lld-link", LLVM_DIRS)
    objs = []
    for src in sources(os.path.join(ROOT, "boot", "efi"), ".c"):
        obj = obj_path(src, "boot")
        os.makedirs(os.path.dirname(obj), exist_ok=True)
        run([clang] + EFI_CFLAGS + ["-c", src, "-o", obj])
        objs.append(obj)
    run([lld_link, "/nologo", "/subsystem:efi_application", "/entry:efi_main",
         "/nodefaultlib", "/out:" + BOOTLOADER] + objs)


def build_user():
    """Builds every program in user/<name>/ into build/user/<name>.elf (static, linked with user/lib)."""
    clang = tool("clang", LLVM_DIRS)
    ld = tool("ld.lld", LLVM_DIRS)
    nasm = tool("nasm", NASM_DIRS)
    udir = os.path.join(ROOT, "user")
    os.makedirs(USER_BUILD, exist_ok=True)

    def compile_dir(folder):
        objs = []
        for src in sources(folder, ".asm"):
            obj = obj_path(src, "user")
            os.makedirs(os.path.dirname(obj), exist_ok=True)
            run([nasm, "-f", "elf64", "-o", obj, src])
            objs.append(obj)
        for src in sources(folder, ".c"):
            obj = obj_path(src, "user")
            os.makedirs(os.path.dirname(obj), exist_ok=True)
            run([clang] + USER_CFLAGS + ["-c", src, "-o", obj])
            objs.append(obj)
        return objs

    lib = compile_dir(os.path.join(udir, "lib"))
    programs = []
    for name in sorted(os.listdir(udir)):
        folder = os.path.join(udir, name)
        if not os.path.isdir(folder) or name in ("lib", "include"):
            continue
        out = os.path.join(USER_BUILD, name + ".elf")
        run([ld, "-nostdlib", "-static", "-z", "max-page-size=4096", "-z", "noexecstack",
             "-T", os.path.join(udir, "linker.ld"), "-o", out] + compile_dir(folder) + lib)
        programs.append(name)
    return programs


POSIX_CFLAGS = [
    "--target=x86_64-unknown-linux-musl", "-std=c11", "-O2", "-g0", "-nostdinc",
    "-isystem", os.path.join(SYSROOT, "include"), "-fno-pic", "-fno-pie",
] + WARNINGS


def link_musl(objs, out, static):
    """Links objects with musl: statically, or dynamically through /lib/ld-musl-x86_64.so.1."""
    ld = tool("ld.lld", LLVM_DIRS)
    lib = os.path.join(SYSROOT, "lib")
    crt = [os.path.join(lib, n) for n in ("crt1.o", "crti.o")]
    common = [ld, "-nostdlib", "-no-pie", "-z", "max-page-size=4096", "-z", "noexecstack", "--gc-sections"]
    if static:
        run(common + ["-static", "-o", out] + crt + objs +
            [os.path.join(lib, "libc.a"), os.path.join(lib, "libopaline_rt.a"), os.path.join(lib, "crtn.o")])
    else:
        run(common + ["--dynamic-linker", LDSO, "-o", out] + crt + objs + ["-L", lib, "-lc", os.path.join(lib, "crtn.o")])


def build_posix():
    """Builds tests/posix/<name>.c against musl: build/posix/<name> (dynamic) and <name>-static."""
    clang = tool("clang", LLVM_DIRS)
    os.makedirs(POSIX_BUILD, exist_ok=True)
    programs = []
    for src in sources(POSIX_SRC, ".c"):
        name = os.path.splitext(os.path.basename(src))[0]
        obj = obj_path(src, "posix")
        os.makedirs(os.path.dirname(obj), exist_ok=True)
        run([clang] + POSIX_CFLAGS + ["-c", src, "-o", obj])
        link_musl([obj], os.path.join(POSIX_BUILD, name + "-static"), static=True)
        link_musl([obj], os.path.join(POSIX_BUILD, name), static=False)
        programs += [name, name + "-static"]
    return programs


def build_programs():
    """Builds each programs/<name>/ against musl into build/programs/<name> (static: the shell must
    start even if the dynamic linker is broken)."""
    clang = tool("clang", LLVM_DIRS)
    os.makedirs(PROGRAMS_BUILD, exist_ok=True)
    programs = []
    for name in sorted(os.listdir(PROGRAMS_SRC)):
        folder = os.path.join(PROGRAMS_SRC, name)
        if not os.path.isdir(folder):
            continue
        objs = []
        for src in sources(folder, ".c"):
            obj = obj_path(src, "programs")
            os.makedirs(os.path.dirname(obj), exist_ok=True)
            run([clang] + POSIX_CFLAGS + ["-c", src, "-o", obj])
            objs.append(obj)
        link_musl(objs, os.path.join(PROGRAMS_BUILD, name), static=True)
        programs.append(name)
    return programs


def make_root_tree(programs, posix_programs=(), musl_programs=()):
    """build/root = rootfs/ + the user programs + the C library and the programs built with it."""
    if os.path.isdir(ROOT_TREE):
        shutil.rmtree(ROOT_TREE)
    shutil.copytree(ROOTFS_SRC, ROOT_TREE)
    for folder in ("dev", "home", "home/user", "root", "tmp", "bin", "usr/bin"):   # mount points and empty folders (git keeps none); /bin and /usr/bin hold efs3.SYMLINKS
        os.makedirs(os.path.join(ROOT_TREE, folder), exist_ok=True)
    for name in programs:
        dest = os.path.join(ROOT_TREE, *SYSTEM_PROGRAMS.get(name, "apps/" + name).split("/"))
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        shutil.copyfile(os.path.join(USER_BUILD, name + ".elf"), dest)
    ldso = os.path.join(ROOT_TREE, *LDSO.strip("/").split("/"))
    os.makedirs(os.path.dirname(ldso), exist_ok=True)
    shutil.copyfile(os.path.join(SYSROOT, "lib", "libc.so"), ldso)   # libc.so is also the dynamic linker
    for name in posix_programs:
        shutil.copyfile(os.path.join(POSIX_BUILD, name), os.path.join(ROOT_TREE, "apps", name))
    for name in musl_programs:
        dest = os.path.join(ROOT_TREE, *SYSTEM_PROGRAMS.get(name, "apps/" + name).split("/"))
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        shutil.copyfile(os.path.join(PROGRAMS_BUILD, name), dest)
    # CPython: /system/bin/python3 finds its prefix (/system) from its own location (Modules/getpath.py);
    # its libpython3.14.so is in /system/lib, which /etc/ld-musl-x86_64.path (rootfs/) adds to the
    # loader's search path; python3-static (every module built in) is the fallback
    shutil.copyfile(cpython.PYTHON, os.path.join(ROOT_TREE, "system", "bin", "python3"))
    shutil.copyfile(cpython.PYTHON_STATIC, os.path.join(ROOT_TREE, "system", "bin", "python3-static"))
    pylib = os.path.join(ROOT_TREE, "system", "lib", "python" + cpython.SHORT)
    shutil.copytree(cpython.LIB_DEST, pylib, ignore=shutil.ignore_patterns(".installed"))
    shutil.copyfile(cpython.LIBPYTHON, os.path.join(ROOT_TREE, "system", "lib", cpython.LIBPYTHON_NAME))
    shutil.copytree(cpython.DYNLOAD, os.path.join(pylib, "lib-dynload"), dirs_exist_ok=True)
    shutil.copytree(cpython.INCLUDE_DEST, os.path.join(ROOT_TREE, "system", "include", "python" + cpython.SHORT))
    # the Python tests run inside OpalineOS (tools/vm.py python_test)
    shutil.copytree(PYTHON_TESTS_SRC, os.path.join(ROOT_TREE, "system", "tests", "python"),
                    ignore=shutil.ignore_patterns("ext"))
    build_test_extension(os.path.join(PYTHON_TESTS_SRC, "ext", "_opalinetest.c"))


def in_root(path):
    """The build/root copy of an OpalineOS path (/system/... -> build/root/system/...)."""
    return os.path.join(ROOT_TREE, *path.strip("/").split("/"))


def build_test_extension(src):
    """Compiles a C extension the way an sdist is built on OpalineOS (setuptools' build_ext):
    with the compiler and flags of the installed _sysconfigdata (CC, CFLAGS, CCSHARED, LDSHARED,
    EXT_SUFFIX), against the installed headers (INCLUDEPY) and libpython (LIBDIR, LDLIBRARY) of
    build/root only, into site-packages. Cross-compiling from Windows adds only what the target has
    by default: its C headers (cpython.SYSTEM_INCLUDES), ld.lld and the C library of build/sysroot."""
    pylib = in_root(f"/system/lib/python{cpython.SHORT}")
    data = {}
    with open(os.path.join(pylib, cpython.SYSCONFIGDATA + ".py"), encoding="utf-8") as f:
        exec(f.read(), data)
    cv = data["build_time_vars"]

    def command(var):   # "clang --target=... -shared" -> [path of clang.exe, "--target=...", "-shared"]
        words = cv[var].split()
        return [tool(words[0], LLVM_DIRS)] + words[1:]
    name = os.path.basename(src)[:-2]
    obj = os.path.join(PYTHON_EXT_BUILD, name + ".o")
    out = os.path.join(pylib, "site-packages", name + cv["EXT_SUFFIX"])   # site.getsitepackages()
    os.makedirs(PYTHON_EXT_BUILD, exist_ok=True)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    run(command("CC") + cv["CFLAGS"].split() + cv["CCSHARED"].split() + cpython.SYSTEM_INCLUDES +
        ["-I", in_root(cv["INCLUDEPY"]), "-c", src, "-o", obj], quiet=True)
    libpython = re.fullmatch(r"lib(.+)\.so", cv["LDLIBRARY"]).group(1)
    run(command("LDSHARED") + ["-fuse-ld=lld", "-nostdlib", "-Wl,-z,defs", obj,
                               "-L", in_root(cv["LIBDIR"]), "-l" + libpython,
                               "-L", os.path.join(SYSROOT, "lib"), "-lc", "-o", out], quiet=True)


def up_to_date(out, inputs):
    """True if out exists and is newer than every input and than this script (whose flags it was
    built with); inputs None (unknown, e.g. no dependency file yet) means stale."""
    if inputs is None or not os.path.isfile(out):
        return False
    t = os.path.getmtime(out)
    return all(os.path.isfile(i) and os.path.getmtime(i) <= t for i in inputs + [os.path.abspath(__file__)])


def depfile_inputs(depfile):
    """The source and headers listed in a clang -MMD dependency file ("obj: src hdr ... \\" lines),
    or None if there is none yet. The repository path has no spaces, so no escapes to undo."""
    if not os.path.isfile(depfile):
        return None
    with open(depfile, encoding="utf-8") as f:
        text = f.read()
    _, _, deps = text.partition(": ")   # "D:\..." has no ": ", the target separator does
    return [d for d in deps.split() if d != "\\"]


def build_kernel():
    clang = tool("clang", LLVM_DIRS)
    ld = tool("ld.lld", LLVM_DIRS)
    nasm = tool("nasm", NASM_DIRS)
    kdir = os.path.join(ROOT, "kernel")
    try:
        gen_keymaps.generate(KEYMAPS_C)   # rewritten only when assets/keymaps changed what it says
    except gen_keymaps.KeymapError as e:
        sys.exit(f"ERROR: {e}")
    objs, stale = [], False
    for src in sources(kdir, ".asm"):
        obj = obj_path(src, "kernel")
        os.makedirs(os.path.dirname(obj), exist_ok=True)
        if not up_to_date(obj, [src]):
            run([nasm, "-f", "elf64", "-o", obj, src])
            stale = True
        objs.append(obj)
    for src in sources(kdir, ".c") + [KEYMAPS_C]:
        obj = obj_path(src, "kernel")
        os.makedirs(os.path.dirname(obj), exist_ok=True)
        if not up_to_date(obj, depfile_inputs(obj + ".d")):
            run([clang] + KERNEL_CFLAGS + ["-MMD", "-MF", obj + ".d", "-c", src, "-o", obj])
            stale = True
        objs.append(obj)
    if not stale and up_to_date(KERNEL, objs + [os.path.join(kdir, "linker.ld")]):
        print("  kernel up to date", flush=True)
        return
    run([ld, "-nostdlib", "-static", "-z", "max-page-size=4096", "-z", "noexecstack",
         "-T", os.path.join(kdir, "linker.ld"), "-o", KERNEL] + objs)


def make_image(path, cmdline=None):
    """Writes a disk image: bootloader, kernel and font on the ESP (and CMDLINE.TXT if given),
    build/root on the EFS3 root partition."""
    files = ["EFI/BOOT/BOOTX64.EFI=" + BOOTLOADER, "OPALINE/KERNEL.ELF=" + KERNEL,
             "OPALINE/CONSOLE.FNT=" + FONT]
    if cmdline is not None:
        cmd_file = os.path.splitext(path)[0] + ".cmdline.txt"
        with open(cmd_file, "w", newline="\n") as f:
            f.write(cmdline + "\n")
        files.append("OPALINE/CMDLINE.TXT=" + cmd_file)
    args = [sys.executable, os.path.join(TOOLS, "mkimage.py"), path, "--root-dir", ROOT_TREE]
    for spec in files:
        args += ["--file", spec]
    run(args, quiet=True)


def write_vmdk(image=IMAGE, vmdk=VMDK):
    """A 'monolithicFlat' VMDK lets VirtualBox use the raw image directly (`image`, in the same
    folder as `vmdk`). VirtualBox stores its own UUIDs in this file, so it is only rewritten when
    the image size changes, and then only the extent and geometry lines (the ddb.uuid.* lines
    VirtualBox added are kept)."""
    sectors = os.path.getsize(image) // 512
    cylinders = min(sectors // (16 * 63), 16383)
    extent = f'RW {sectors} FLAT "{os.path.basename(image)}" 0'
    if os.path.isfile(vmdk):
        with open(vmdk, encoding="utf-8") as f:
            text = f.read()
        if extent in text:
            return
        text = re.sub(r'^RW \d+ FLAT .*$', extent, text, flags=re.M)
        text = re.sub(r'^ddb\.geometry\.cylinders=.*$', f'ddb.geometry.cylinders="{cylinders}"', text, flags=re.M)
        with open(vmdk, "w", newline="\n") as f:
            f.write(text)
        return
    with open(vmdk, "w", newline="\n") as f:
        f.write(f"""# Disk DescriptorFile
version=1
CID=0a11e05e
parentCID=ffffffff
createType="monolithicFlat"

# Extent description
{extent}

# The Disk Data Base
#DDB

ddb.virtualHWVersion = "4"
ddb.adapterType="ide"
ddb.geometry.cylinders="{cylinders}"
ddb.geometry.heads="16"
ddb.geometry.sectors="63"
""")


def main():
    ap = argparse.ArgumentParser(description="Build OpalineOS")
    ap.add_argument("--clean", action="store_true", help="delete build/ first (the VirtualBox descriptor is kept)")
    args = ap.parse_args()

    if args.clean and os.path.isdir(BUILD):
        for name in os.listdir(BUILD):
            if name == os.path.basename(VMDK):
                continue
            path = os.path.join(BUILD, name)
            shutil.rmtree(path) if os.path.isdir(path) else os.remove(path)
    os.makedirs(BUILD, exist_ok=True)

    print("[1/6] bootloader", flush=True)
    build_bootloader()
    print("[2/6] C library (musl) and libraries (zlib, SQLite, libffi)", flush=True)
    musl.build()
    zlib_port.build()
    sqlite_port.build()
    libffi_port.build()
    print("[3/6] Python (CPython)", flush=True)
    cpython.build()
    cpython.install_stdlib()
    cpython.install_headers()
    cpython.gen_sysconfigdata()
    print("[4/6] user programs", flush=True)
    programs = build_user()
    make_root_tree(programs, build_posix(), build_programs())
    print("[5/6] kernel", flush=True)
    build_kernel()
    print("[6/6] disk image", flush=True)
    make_image(IMAGE)
    write_vmdk()
    print(f"OK: {os.path.relpath(IMAGE, ROOT)}")


if __name__ == "__main__":
    main()
