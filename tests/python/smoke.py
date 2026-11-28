# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The OpalineOS authors
"""Smoke test of CPython on OpalineOS (stage E7.1), run by tools/vm.py python_test().

Installed as /system/tests/python/smoke.py. Every check runs; each failure is printed with its
error, and PYTHON_SMOKE_OK is printed only when all of them passed.
"""
import sys
import traceback

CHECKS = []


def check(fn):
    CHECKS.append(fn)
    return fn


@check
def os_basics():
    import os
    assert os.getpid() > 0
    assert os.path.isdir("/system/lib")
    assert os.getcwd().startswith("/")
    assert os.uname().sysname


@check
def json_round_trip():
    import json
    data = {"a": [1, 2.5, None, True], "b": "texto ç"}
    assert json.loads(json.dumps(data)) == data


@check
def regular_expressions():
    import re
    m = re.match(r"(\w+)-(\d+)", "opaline-42")
    assert m and m.group(1) == "opaline" and int(m.group(2)) == 42


@check
def datetime_arithmetic():
    import datetime
    d = datetime.date(2026, 2, 28) + datetime.timedelta(days=1)
    assert d == datetime.date(2026, 3, 1)
    assert datetime.datetime.now().year >= 2024


@check
def collections_itertools_functools():
    import collections
    import functools
    import itertools
    assert collections.Counter("abracadabra").most_common(1) == [("a", 5)]
    assert list(itertools.islice(itertools.count(3), 3)) == [3, 4, 5]
    assert functools.reduce(lambda x, y: x * y, range(1, 6)) == 120


@check
def subprocess_echo():
    import subprocess
    r = subprocess.run(["/system/bin/sh", "-c", "echo hi"], capture_output=True, timeout=60)
    assert r.stdout == b"hi\n", (r.returncode, r.stdout, r.stderr)
    assert r.returncode == 0


@check
def threads_with_lock():
    import threading
    lock = threading.Lock()
    counter = [0]

    def work():
        for _ in range(1000):
            with lock:
                counter[0] += 1
    threads = [threading.Thread(target=work) for _ in range(4)]
    for t in threads:
        t.start()
    for t in threads:
        t.join(60)
    assert not any(t.is_alive() for t in threads)
    assert counter[0] == 4000, counter[0]


@check
def itimer_sigalrm():
    import signal
    import time
    fired = []
    old = signal.signal(signal.SIGALRM, lambda signum, frame: fired.append(signum))
    try:
        signal.setitimer(signal.ITIMER_REAL, 0.05)
        deadline = time.monotonic() + 10
        while not fired and time.monotonic() < deadline:
            time.sleep(0.01)
    finally:
        signal.setitimer(signal.ITIMER_REAL, 0)
        signal.signal(signal.SIGALRM, old)
    assert fired == [signal.SIGALRM], fired


@check
def select_on_pipe():
    import os
    import select
    r, w = os.pipe()
    try:
        assert select.select([r], [], [], 0) == ([], [], [])
        os.write(w, b"x")
        assert select.select([r], [], [], 5)[0] == [r]
        assert os.read(r, 1) == b"x"
    finally:
        os.close(r)
        os.close(w)


@check
def socket_importable():
    import socket
    assert socket.AF_INET


@check
def hashlib_sha256():
    import hashlib
    assert hashlib.sha256(b"abc").hexdigest() == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"


@check
def unicodedata_name():
    import unicodedata
    assert unicodedata.name("ç") == "LATIN SMALL LETTER C WITH CEDILLA"


@check
def pathlib_non_ascii_name():
    import pathlib
    p = pathlib.Path("/tmp") / "ação.txt"
    try:
        p.write_text("olá, Opaline\n", encoding="utf-8")
        assert p.read_text(encoding="utf-8") == "olá, Opaline\n"
        assert "ação.txt" in [q.name for q in pathlib.Path("/tmp").iterdir()]
    finally:
        p.unlink(missing_ok=True)


@check
def monotonic_advances():
    import time
    a = time.monotonic()
    time.sleep(0.02)
    b = time.monotonic()
    assert b > a, (a, b)


@check
def random_numbers():
    import random
    rng = random.Random(42)
    assert [rng.randrange(100) for _ in range(3)] == [81, 14, 3]
    assert 0 <= random.random() < 1


@check
def struct_pack():
    import struct
    assert struct.pack("<IhB", 1, -2, 3) == b"\x01\x00\x00\x00\xfe\xff\x03"
    assert struct.unpack("<IhB", b"\x01\x00\x00\x00\xfe\xff\x03") == (1, -2, 3)


@check
def pickle_round_trip():
    import pickle
    data = {"n": 1, "l": [1.5, "x"], "t": (None, b"\x00")}
    assert pickle.loads(pickle.dumps(data)) == data


@check
def asyncio_run():
    import asyncio

    async def main():
        await asyncio.sleep(0.01)
        return 7
    assert asyncio.run(main()) == 7


@check
def tempdir_and_shutil_copy():
    import os
    import shutil
    import tempfile
    with tempfile.TemporaryDirectory() as d:
        src = os.path.join(d, "a.txt")
        with open(src, "w") as f:
            f.write("copy me\n")
        dst = shutil.copy(src, os.path.join(d, "b.txt"))
        with open(dst) as f:
            assert f.read() == "copy me\n"
    assert not os.path.exists(d)


@check
def sysconfig_paths():
    import sysconfig
    paths = sysconfig.get_paths()
    assert paths["stdlib"] == "/system/lib/python3.14", paths
    assert sysconfig.get_config_var("prefix") == "/system"
    assert sysconfig.get_config_var("LIBDIR") == "/system/lib"


# ---- the two interpreters (stage E7.4): python3 = libpython3.14.so + lib-dynload, python3-static ----

# the interpreter under test: "dynamic" (/system/bin/python3) or "static" (/system/bin/python3-static),
# given by tools/vm.py as the first argument
KIND = sys.argv[1] if len(sys.argv) > 1 else "dynamic"
DYNLOAD = "/system/lib/python3.14/lib-dynload"
SUFFIX = ".cpython-314-x86_64-linux-musl.so"
# lib-dynload modules of python3 (built in in python3-static), one of each kind of library they use
EXTENSIONS = ("zlib", "binascii", "_sqlite3", "_ctypes", "_decimal", "pyexpat", "math", "_sha2", "_socket")


@check
def interpreter_kind():
    import importlib.machinery
    import sysconfig
    assert KIND in ("dynamic", "static"), KIND
    assert sys.executable == "/system/bin/python3" + ("-static" if KIND == "static" else ""), sys.executable
    # the bootstrap modules (Modules/Setup.bootstrap.in) are built in in both
    assert {"posix", "_io", "_thread", "_datetime"} <= set(sys.builtin_module_names)
    for name in EXTENSIONS:
        mod = __import__(name)
        if KIND == "static":
            assert name in sys.builtin_module_names and not hasattr(mod, "__file__"), name
        else:
            assert name not in sys.builtin_module_names, name
            assert mod.__file__ == f"{DYNLOAD}/{name}{SUFFIX}", mod.__file__
            assert isinstance(mod.__spec__.loader, importlib.machinery.ExtensionFileLoader), mod.__spec__
    # both read the same _sysconfigdata: the shared build (python3-static is the fallback of the same build)
    assert sysconfig.get_config_var("Py_ENABLE_SHARED") == 1
    assert sysconfig.get_config_var("LDLIBRARY") == "libpython3.14.so"
    assert sysconfig.get_config_var("EXT_SUFFIX") == SUFFIX
    assert importlib.machinery.EXTENSION_SUFFIXES[0] == SUFFIX, importlib.machinery.EXTENSION_SUFFIXES


@check
def decimal_arithmetic():
    import decimal
    assert decimal.Decimal("0.1") + decimal.Decimal("0.2") == decimal.Decimal("0.3")
    with decimal.localcontext() as ctx:
        ctx.prec = 30
        assert str(decimal.Decimal(1) / decimal.Decimal(7)) == "0.142857142857142857142857142857"
    import _decimal
    assert _decimal.__name__ == "_decimal"


@check
def elementtree_parse():
    import xml.etree.ElementTree as ET
    root = ET.fromstring("<a x='1'><b>texto</b><b>ç</b></a>")
    assert root.get("x") == "1"
    assert [b.text for b in root.findall("b")] == ["texto", "ç"]
    import pyexpat
    assert pyexpat.EXPAT_VERSION


# ---- zlib and the archive formats on top of it (stage E7.3) ----

def mib_of_data():
    """1 MiB: half repetitive (compresses well), half SHA-256 output (does not)."""
    import hashlib
    return bytes(range(256)) * 2048 + b"".join(hashlib.sha256(i.to_bytes(4, "little")).digest() for i in range(16384))


@check
def zlib_round_trip():
    import zlib
    data = mib_of_data()
    assert len(data) == 1 << 20
    assert zlib.adler32(data) == 0x6FA5AC73, hex(zlib.adler32(data))
    assert zlib.crc32(data) == 0x999CE5E6, hex(zlib.crc32(data))
    packed = zlib.compress(data, 9)
    assert len(packed) < 600 * 1024, len(packed)
    assert zlib.decompress(packed) == data
    # streaming, with a copy of the decompressor in the middle (inflateCopy)
    d = zlib.decompressobj()
    head = d.decompress(packed[:100000])
    twin = d.copy()
    assert head + d.decompress(packed[100000:]) + d.flush() == data
    assert head + twin.decompress(packed[100000:]) + twin.flush() == data


@check
def binascii_crc32_is_zlib():
    import binascii
    import zlib
    data = mib_of_data()
    assert binascii.crc32(data) == zlib.crc32(data) == 0x999CE5E6
    assert binascii.crc32(data[1000:], binascii.crc32(data[:1000])) == zlib.crc32(data)


@check
def gzip_file():
    import gzip
    import os
    path = "/tmp/smoke-gzip.gz"
    data = mib_of_data()
    try:
        with gzip.open(path, "wb") as f:
            f.write(data)
        with open(path, "rb") as f:
            assert f.read(2) == b"\x1f\x8b"
        assert os.path.getsize(path) < len(data)
        with gzip.open(path, "rb") as f:
            assert f.read() == data
    finally:
        if os.path.exists(path):
            os.remove(path)


@check
def zipfile_deflated():
    import os
    import zipfile
    path = "/tmp/smoke-zip.zip"
    data = mib_of_data()
    try:
        with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as z:
            z.writestr("data.bin", data)
            z.writestr("dir/olá.txt", "texto ç\n")
        with zipfile.ZipFile(path) as z:
            assert z.testzip() is None
            assert sorted(z.namelist()) == ["data.bin", "dir/olá.txt"]
            assert all(i.compress_type == zipfile.ZIP_DEFLATED for i in z.infolist())
            assert z.getinfo("data.bin").compress_size < len(data)
            assert z.read("data.bin") == data
            assert z.read("dir/olá.txt").decode() == "texto ç\n"
    finally:
        if os.path.exists(path):
            os.remove(path)


@check
def tarfile_gz():
    import os
    import tarfile
    import tempfile
    data = mib_of_data()
    with tempfile.TemporaryDirectory(dir="/tmp") as d:
        tree = os.path.join(d, "tree")
        os.makedirs(os.path.join(tree, "sub"))
        with open(os.path.join(tree, "sub", "data.bin"), "wb") as f:
            f.write(data)
        with open(os.path.join(tree, "a.txt"), "w") as f:
            f.write("tar me\n")
        archive = os.path.join(d, "tree.tar.gz")
        with tarfile.open(archive, "w:gz") as t:
            t.add(tree, arcname="tree")
        with open(archive, "rb") as f:
            assert f.read(2) == b"\x1f\x8b"
        out = os.path.join(d, "out")
        with tarfile.open(archive, "r:gz") as t:
            assert sorted(t.getnames()) == ["tree", "tree/a.txt", "tree/sub", "tree/sub/data.bin"]
            t.extractall(out, filter="data")
        with open(os.path.join(out, "tree", "sub", "data.bin"), "rb") as f:
            assert f.read() == data
        with open(os.path.join(out, "tree", "a.txt")) as f:
            assert f.read() == "tar me\n"


# ---- sqlite3 (stage E7.3) ----

@check
def sqlite_version_and_options():
    import sqlite3
    print(f"sqlite3.sqlite_version {sqlite3.sqlite_version}")
    assert sqlite3.sqlite_version_info >= (3, 54, 0), sqlite3.sqlite_version
    con = sqlite3.connect(":memory:")
    options = {row[0] for row in con.execute("PRAGMA compile_options")}
    con.close()
    for want in ("THREADSAFE=1", "ENABLE_FTS5", "ENABLE_MATH_FUNCTIONS", "OMIT_LOAD_EXTENSION", "DQS=0"):
        assert want in options, (want, sorted(options))
    assert sqlite3.threadsafety == 3, sqlite3.threadsafety
    assert not hasattr(sqlite3.Connection, "enable_load_extension")


@check
def sqlite_rows_and_index():
    import sqlite3
    con = sqlite3.connect(":memory:")
    con.execute("CREATE TABLE item (id INTEGER PRIMARY KEY, name TEXT NOT NULL, price REAL)")
    con.execute("CREATE INDEX item_name ON item (name)")
    with con:   # one transaction
        con.executemany("INSERT INTO item (name, price) VALUES (?, ?)",
                        ((f"item-{i:04d}", i * 0.5) for i in range(1000)))
    assert con.execute("SELECT count(*), sum(price) FROM item").fetchone() == (1000, 249750.0)
    query = "SELECT id, price FROM item WHERE name = ?"
    plan = " ".join(str(row[-1]) for row in con.execute("EXPLAIN QUERY PLAN " + query, ("item-0421",)))
    assert "USING INDEX item_name" in plan, plan
    assert con.execute(query, ("item-0421",)).fetchall() == [(422, 210.5)]
    try:
        con.execute('SELECT "no_such_column" FROM item')   # SQLITE_DQS=0: not a string literal
        raise AssertionError("double-quoted string accepted as a literal")
    except sqlite3.OperationalError:
        pass
    con.close()


@check
def sqlite_fts5_and_math():
    import sqlite3
    con = sqlite3.connect(":memory:")
    con.execute("CREATE VIRTUAL TABLE doc USING fts5(title, body)")
    con.executemany("INSERT INTO doc VALUES (?, ?)", [
        ("kernel", "the opaline kernel speaks the linux system call interface"),
        ("python", "cpython runs on musl inside opaline"),
        ("shell", "a small shell for the console"),
    ])
    hits = [row[0] for row in con.execute("SELECT title FROM doc WHERE doc MATCH ? ORDER BY rank", ("opaline",))]
    assert sorted(hits) == ["kernel", "python"], hits
    assert con.execute("SELECT title FROM doc WHERE doc MATCH 'console AND shell'").fetchall() == [("shell",)]
    assert con.execute("SELECT sqrt(16.0), pow(2, 10), floor(2.7)").fetchone() == (4.0, 1024.0, 2.0)
    con.close()


@check
def sqlite_serialize_round_trip():
    import sqlite3
    con = sqlite3.connect(":memory:")
    con.execute("CREATE TABLE t (k TEXT PRIMARY KEY, v BLOB)")
    with con:
        con.executemany("INSERT INTO t VALUES (?, ?)", ((f"k{i}", bytes([i]) * i) for i in range(200)))
    image = con.serialize()
    assert image[:16] == b"SQLite format 3\x00"
    con.close()
    copy = sqlite3.connect(":memory:")
    copy.deserialize(image)
    assert copy.execute("SELECT count(*), sum(length(v)) FROM t").fetchone() == (200, sum(range(200)))
    assert copy.execute("SELECT v FROM t WHERE k = 'k7'").fetchone() == (b"\x07" * 7,)
    copy.close()


@check
def sqlite_file_survives_reopen():
    import os
    import sqlite3
    path = "/tmp/smoke-sqlite.db"
    for p in (path, path + "-journal"):
        if os.path.exists(p):
            os.remove(p)
    try:
        con = sqlite3.connect(path)
        con.execute("CREATE TABLE note (id INTEGER PRIMARY KEY, text TEXT)")
        with con:
            con.executemany("INSERT INTO note (text) VALUES (?)", ((f"nota {i} ção",) for i in range(300)))
        con.close()
        assert os.path.getsize(path) > 0
        con = sqlite3.connect(path)
        assert con.execute("PRAGMA integrity_check").fetchone() == ("ok",)
        assert con.execute("SELECT count(*) FROM note").fetchone() == (300,)
        assert con.execute("SELECT text FROM note WHERE id = 300").fetchone() == ("nota 299 ção",)
        with con:
            con.execute("DELETE FROM note WHERE id > 100")
        con.close()
        con = sqlite3.connect(path)
        assert con.execute("SELECT count(*) FROM note").fetchone() == (100,)
        con.close()
    finally:
        for p in (path, path + "-journal"):
            if os.path.exists(p):
                os.remove(p)


def _ffi():
    """_ctypes (the C half of ctypes, on libffi) plus the few definitions of Lib/ctypes/__init__.py
    the ctypes checks below use, so that they run in python3-static too: there the ctypes package
    cannot be imported (its import runs PyDLL(None), which needs dlopen). The package itself, with
    Structure and Union, is checked further down with the dynamic python3."""
    import types
    import _ctypes as C

    class c_char(C._SimpleCData):
        _type_ = "c"

    class c_int(C._SimpleCData):
        _type_ = "i"

    class c_double(C._SimpleCData):
        _type_ = "d"

    class c_size_t(C._SimpleCData):      # c_ulong: size_t is unsigned long on x86-64
        _type_ = "L"

    class c_void_p(C._SimpleCData):
        _type_ = "P"

    class c_char_p(C._SimpleCData):
        _type_ = "z"

    class py_object(C._SimpleCData):
        _type_ = "O"

    def functype(restype, *argtypes, flags=C.FUNCFLAG_CDECL):    # CFUNCTYPE / PYFUNCTYPE
        class Function(C.CFuncPtr):
            _argtypes_, _restype_, _flags_ = argtypes, restype, flags
        return Function

    def POINTER(cls):
        try:
            return cls.__pointer_type__
        except AttributeError:
            return type(f"LP_{cls.__name__}", (C._Pointer,), {"_type_": cls})

    pyapi = C.FUNCFLAG_CDECL | C.FUNCFLAG_PYTHONAPI
    cast_fn = functype(py_object, c_void_p, py_object, py_object, flags=pyapi)(C._cast_addr)
    string_at_fn = functype(py_object, c_void_p, c_int, flags=pyapi)(C._string_at_addr)

    def create_string_buffer(init):
        buf = (c_char * (len(init) + 1))()
        buf.value = init
        return buf
    return types.SimpleNamespace(
        C=C, c_char=c_char, c_int=c_int, c_double=c_double, c_size_t=c_size_t, c_void_p=c_void_p,
        c_char_p=c_char_p, functype=functype, POINTER=POINTER, create_string_buffer=create_string_buffer,
        cast=lambda obj, typ: cast_fn(obj, obj, typ), string_at=lambda ptr, size=-1: string_at_fn(ptr, size),
        memmove=functype(c_void_p, c_void_p, c_void_p, c_size_t)(C._memmove_addr),
        memset=functype(c_void_p, c_void_p, c_int, c_size_t)(C._memset_addr))


@check
def ctypes_arrays_pointers_byref():
    f = _ffi()
    C = f.C
    IntArray = f.c_int * 5
    a = IntArray(1, 2, 3, 4, 5)
    assert (len(a), C.sizeof(a), list(a)) == (5, 20, [1, 2, 3, 4, 5])
    p = f.cast(a, f.POINTER(f.c_int))
    assert p[3] == 4
    p[3] = 40
    assert a[3] == 40 and p.contents.value == 1
    src = IntArray(7, 8, 9, 10, 11)
    f.memmove(C.byref(a, 4), C.byref(src, 8), 8)      # a[1:3] = src[2:4], through ffi_call
    assert list(a) == [1, 9, 10, 40, 5]
    q = f.POINTER(f.c_int)(f.c_int(-6))
    assert q.contents.value == -6 and bool(f.POINTER(f.c_int)()) is False


@check
def ctypes_memory_functions():
    f = _ffi()
    C = f.C
    buf = f.create_string_buffer(b"opaline")
    assert C.sizeof(buf) == 8 and buf.value == b"opaline" and buf.raw == b"opaline\0"
    f.memset(buf, ord("x"), 3)
    assert buf.value == b"xxxline"
    assert f.string_at(C.addressof(buf), 4) == b"xxxl" and f.string_at(C.addressof(buf)) == b"xxxline"
    assert f.cast(buf, f.c_char_p).value == b"xxxline"
    assert f.c_char_p(b"text").value == b"text"
    assert f.cast(buf, f.c_void_p).value == C.addressof(buf)


@check
def ctypes_callbacks():
    f = _ffi()
    calls = []

    def scale(n, x):
        calls.append((n, x))
        return n * x + 0.5
    Scale = f.functype(f.c_double, f.c_int, f.c_double)
    cb = Scale(scale)                       # a libffi closure that calls the Python function
    assert cb(3, 2.5) == 8.0 and calls == [(3, 2.5)]
    again = Scale(f.cast(cb, f.c_void_p).value)   # the same code, as a plain function pointer
    assert again(4, 0.25) == 1.5 and calls[-1] == (4, 0.25)
    Apply = f.functype(f.c_double, Scale, f.c_int, f.c_double)
    ap = Apply(lambda fn, n, x: fn(n, x) * 2)
    via = Apply(f.cast(ap, f.c_void_p).value)
    assert via(cb, 5, 1.0) == 11.0 and calls[-1] == (5, 1.0)


# ---- dlopen: the ctypes package, a third-party-style C extension (stage E7.4) ----

# checks that only the dynamic python3 can pass: python3-static lists them as skipped, with the reason
SKIPPED = []
NO_DLOPEN = ("python3-static cannot dlopen (musl's static dlopen() always fails), so neither "
             "CDLL(None) nor a .so module can be loaded there")


def dynamic_only(reason):
    def register(fn):
        if KIND == "static":
            SKIPPED.append((fn.__name__, reason))
            return fn
        return check(fn)
    return register


@check
def ctypes_package_import():
    if KIND == "static":
        try:
            import ctypes  # noqa: F401
        except OSError as e:          # pythonapi = PyDLL(None) in ctypes/__init__.py
            print(f"smoke: import ctypes in python3-static: OSError: {e} (expected)")
            return
        raise AssertionError("import ctypes worked without dlopen")
    import ctypes
    import ctypes.util
    assert ctypes.__file__ == "/system/lib/python3.14/ctypes/__init__.py", ctypes.__file__
    # dl_iterate_phdr: the loaded libraries
    assert any(p.endswith("/libpython3.14.so") for p in ctypes.util.dllist()), ctypes.util.dllist()


@dynamic_only(NO_DLOPEN)
def ctypes_libc_through_cdll_none():
    import ctypes
    libc = ctypes.CDLL(None)          # dlopen(NULL): the program and its libraries, libc among them
    buf = ctypes.create_string_buffer(64)
    libc.snprintf.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p]   # then "...": variadic
    n = libc.snprintf(buf, len(buf), b"%s-%d-%.2f-%c-%lld", b"opaline", ctypes.c_int(42), ctypes.c_double(2.5),
                      ctypes.c_int(ord("x")), ctypes.c_longlong(-2 ** 40))
    assert buf.value == b"opaline-42-2.50-x-%d" % -2 ** 40 and n == len(buf.value), (buf.value, n)
    libc.strlen.argtypes, libc.strlen.restype = [ctypes.c_char_p], ctypes.c_size_t
    assert libc.strlen(b"opaline") == 7 and libc.strlen(buf) == n
    values = [5, -1, 9, 3, 0, 7, -12]
    arr = (ctypes.c_int * len(values))(*values)
    Compare = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int))
    calls = []

    def compare(a, b):
        calls.append(1)
        return (a[0] > b[0]) - (a[0] < b[0])
    libc.qsort.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_size_t, Compare]
    libc.qsort.restype = None
    libc.qsort(arr, len(arr), ctypes.sizeof(ctypes.c_int), Compare(compare))
    assert list(arr) == sorted(values) and calls, list(arr)


@dynamic_only(NO_DLOPEN)
def ctypes_pythonapi():
    import ctypes
    api = ctypes.pythonapi            # libpython3.14.so's functions, through dlopen(NULL)
    api.PyLong_FromLong.argtypes, api.PyLong_FromLong.restype = [ctypes.c_long], ctypes.py_object
    assert api.PyLong_FromLong(-123456789) == -123456789
    api.PyUnicode_FromString.argtypes, api.PyUnicode_FromString.restype = [ctypes.c_char_p], ctypes.py_object
    assert api.PyUnicode_FromString("opaline é".encode()) == "opaline é"
    api.Py_GetVersion.restype = ctypes.c_char_p
    assert api.Py_GetVersion().startswith(b"3.14.7"), api.Py_GetVersion()


@dynamic_only(NO_DLOPEN)
def ctypes_structures_unions_bitfields():
    from ctypes import (Structure, Union, c_char, c_int, c_double, c_float, c_uint, c_uint8, c_uint32,
                        sizeof, alignment)

    class Point(Structure):
        _fields_ = [("x", c_int), ("y", c_int)]

    class Rect(Structure):
        _fields_ = [("tag", c_char), ("tl", Point), ("br", Point), ("area", c_double)]
    assert (sizeof(Point), alignment(Point)) == (8, 4)
    assert (sizeof(Rect), alignment(Rect)) == (32, 8)
    assert (Rect.tag.offset, Rect.tl.offset, Rect.br.offset, Rect.area.offset) == (0, 4, 12, 24)
    r = Rect(b"r", Point(1, 2), Point(4, 6), 12.0)
    r.br.y = 7                         # nested: writes into r's own memory
    assert (r.tl.x, r.br.y, bytes(r)[12:20]) == (1, 7, (4).to_bytes(4, "little") + (7).to_bytes(4, "little"))

    class Word(Union):
        _fields_ = [("i", c_uint32), ("f", c_float), ("b", c_uint8 * 4)]
    w = Word()
    w.f = 1.0
    assert sizeof(Word) == 4 and w.i == 0x3F800000 and list(w.b) == [0, 0, 0x80, 0x3F]

    class Flags(Structure):
        _fields_ = [("a", c_uint, 3), ("b", c_uint, 5), ("c", c_uint, 24)]
    f = Flags(5, 17, 0xABCDEF)
    assert sizeof(Flags) == 4 and int.from_bytes(bytes(f), "little") == 5 | 17 << 3 | 0xABCDEF << 8
    f.a = 9                            # 3 bits: 9 & 7
    assert (f.a, f.b, f.c) == (1, 17, 0xABCDEF)


@dynamic_only(NO_DLOPEN)
def ctypes_structures_by_value():
    import ctypes
    from ctypes import Structure, c_int, c_long, c_longlong, c_double

    class Point(Structure):            # 8 bytes: in one register
        _fields_ = [("x", c_int), ("y", c_int)]

    class Box(Structure):              # 40 bytes: in memory
        _fields_ = [("lo", Point), ("hi", Point), ("weight", c_double), ("id", c_longlong), ("n", c_longlong)]
    PointFn = ctypes.CFUNCTYPE(c_long, Point, c_int)
    cb = PointFn(lambda p, k: (p.x * 1000 + p.y) * k)
    assert cb(Point(3, -4), 2) == 5992
    via = PointFn(ctypes.cast(cb, ctypes.c_void_p).value)    # the closure as a plain function pointer
    assert via(Point(-1, 5), 3) == -2985
    BoxFn = ctypes.CFUNCTYPE(c_double, Box)
    box = BoxFn(lambda b: (b.hi.x - b.lo.x) * (b.hi.y - b.lo.y) * b.weight + b.id + b.n)
    assert BoxFn(ctypes.cast(box, ctypes.c_void_p).value)(Box(Point(1, 1), Point(4, 3), 0.5, 100, 7)) == 110.0
    # returned by value: by C functions (a Python callback cannot return a Structure: ctypes'
    # callbacks.c only accepts result types with a setfunc, so CFUNCTYPE(Point, ...) raises TypeError)
    libc = ctypes.CDLL(None)

    class div_t(Structure):            # 8 bytes, returned in rax
        _fields_ = [("quot", c_int), ("rem", c_int)]

    class lldiv_t(Structure):          # 16 bytes, returned in rax:rdx
        _fields_ = [("quot", c_longlong), ("rem", c_longlong)]
    libc.div.argtypes, libc.div.restype = [c_int, c_int], div_t
    libc.lldiv.argtypes, libc.lldiv.restype = [c_longlong, c_longlong], lldiv_t
    d, ld = libc.div(-7, 2), libc.lldiv(10 ** 15 + 7, 1000)
    assert (d.quot, d.rem, ld.quot, ld.rem) == (-3, -1, 10 ** 12, 7)
    try:
        ctypes.CFUNCTYPE(Point, c_int)(lambda k: Point(k, k))
    except TypeError:
        pass
    else:
        raise AssertionError("a callback returning a Structure was accepted")


@dynamic_only(NO_DLOPEN)
def ctypes_util_find_library():
    import ctypes
    import ctypes.util
    # ldconfig, gcc/cc and ld are tried and are absent: no name rather than an error
    name = ctypes.util.find_library("c")
    assert name is None or ctypes.CDLL(name).strlen(b"abc") == 3, name
    print(f"smoke: ctypes.util.find_library('c') = {name!r}")


@check
def headers_and_site_packages():
    import os
    import site
    import sysconfig
    include = "/system/include/python3.14"
    assert sysconfig.get_paths()["include"] == sysconfig.get_config_var("INCLUDEPY") == include
    for header in ("Python.h", "pyconfig.h", "cpython/object.h", "internal/pycore_object.h"):
        assert os.path.isfile(f"{include}/{header}"), header
    packages = "/system/lib/python3.14/site-packages"
    assert sysconfig.get_paths()["platlib"] == packages
    assert packages in site.getsitepackages() and packages in sys.path, (site.getsitepackages(), sys.path)


@dynamic_only(NO_DLOPEN)
def c_extension_from_site_packages():
    import platform
    import _opalinetest as m          # tests/python/ext/_opalinetest.c, built against the installed headers
    assert m.__file__ == f"/system/lib/python3.14/site-packages/_opalinetest{SUFFIX}", m.__file__
    assert m.add(2, 40) == 42 and m.add(-2 ** 62, -2 ** 62) == -2 ** 63
    assert m.ANSWER == 42 and m.BUILT_WITH == platform.python_version() == "3.14.7"
    for call, error in ((lambda: m.fail(), ValueError), (lambda: m.add(2 ** 62, 2 ** 62), OverflowError),
                        (lambda: m.add("1", 2), TypeError)):
        try:
            call()
        except error:
            pass
        else:
            raise AssertionError(f"{error.__name__} not raised")


@check
def statvfs_root():
    import os
    st = os.statvfs("/")
    assert st.f_bsize == 4096 and st.f_namemax == 255, st
    assert st.f_blocks > st.f_bfree > 0 and st.f_bavail <= st.f_bfree, st
    fd = os.open("/system/bin/python3", os.O_RDONLY)
    try:
        assert os.fstatvfs(fd).f_blocks == st.f_blocks
    finally:
        os.close(fd)


@dynamic_only("measured once, by the run of the dynamic python3")
def startup_time():
    import subprocess
    import time
    medians = {}
    for exe in ("/system/bin/python3", "/system/bin/python3-static"):
        times = []
        for _ in range(5):
            start = time.perf_counter()
            subprocess.run([exe, "-c", "pass"], check=True)
            times.append(time.perf_counter() - start)
        medians[exe] = sorted(times)[2]
    print("smoke: startup, median of 5 `-c pass`: "
          + ", ".join(f"{exe} {t * 1000:.0f} ms" for exe, t in medians.items()))
    assert all(t < 10 for t in medians.values()), medians


# ---- AF_UNIX sockets and multiprocessing (stage E7.5) ----
# multiprocessing with the "fork" start method: its locks, semaphores and queues are SemLocks
# (musl's sem_open, files in /dev/shm), shared_memory is shm_open (/dev/shm too)

def _unlink_quietly(*paths):
    import os
    for p in paths:
        try:
            os.unlink(p)
        except FileNotFoundError:
            pass


@check
def unix_stream_echo_server():
    import socket
    import threading
    path = "/tmp/smoke-unix-stream.sock"
    _unlink_quietly(path)
    srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        srv.bind(path)
        srv.listen(1)
        srv.settimeout(30)

        def serve():
            conn, _ = srv.accept()
            with conn:
                while data := conn.recv(1024):
                    conn.sendall(data.upper())
        t = threading.Thread(target=serve)
        t.start()
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as c:
            c.settimeout(30)
            c.connect(path)
            assert c.getpeername() == path, c.getpeername()
            c.sendall(b"hello over af_unix")
            got = b""
            while len(got) < 18 and (part := c.recv(1024)):
                got += part
            c.shutdown(socket.SHUT_WR)
            assert c.recv(16) == b""
        t.join(30)
        assert got == b"HELLO OVER AF_UNIX" and not t.is_alive(), got
    finally:
        srv.close()
        _unlink_quietly(path)


@check
def unix_socketpair_send_fds():
    import os
    import socket
    a, b = socket.socketpair()
    r, w = os.pipe()
    try:
        assert a.family == socket.AF_UNIX
        socket.send_fds(a, [b"fd"], [w])
        msg, fds, flags, _ = socket.recv_fds(b, 16, 1)
        assert msg == b"fd" and len(fds) == 1 and fds[0] not in (r, w), (msg, fds)
        assert os.get_inheritable(fds[0])   # recv_fds passes no MSG_CMSG_CLOEXEC: no FD_CLOEXEC
        os.write(fds[0], b"through the passed fd")
        os.close(fds[0])
        assert os.read(r, 64) == b"through the passed fd"
    finally:
        for s in (a, b):
            s.close()
        os.close(r)
        os.close(w)


@check
def unix_datagrams_with_addresses():
    import socket
    pa, pb = "/tmp/smoke-dgram-a.sock", "/tmp/smoke-dgram-b.sock"
    _unlink_quietly(pa, pb)
    a = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
    b = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
    try:
        a.bind(pa)
        b.bind(pb)
        b.settimeout(30)
        a.settimeout(30)
        a.sendto(b"ping", pb)
        data, addr = b.recvfrom(64)
        assert (data, addr) == (b"ping", pa), (data, addr)
        b.sendto(b"pong", addr)
        assert a.recvfrom(64) == (b"pong", pb)
    finally:
        a.close()
        b.close()
        _unlink_quietly(pa, pb)


def _fork_context():
    import multiprocessing
    return multiprocessing.get_context("fork")


def _square(x):
    return x * x


def _echo_from_queue(q_in, q_out):
    q_out.put(("echo", q_in.get(timeout=30)))


def _increment(counter, lock, n):
    for _ in range(n):
        with lock:
            counter.value += 1


def _write_shared_memory(name):
    from multiprocessing import shared_memory
    shm = shared_memory.SharedMemory(name=name, track=False)
    shm.buf[:5] = b"child"
    shm.close()


@check
def multiprocessing_pool_map():
    pool = _fork_context().Pool(2)
    try:
        assert pool.map_async(_square, range(10)).get(60) == [x * x for x in range(10)]
        pool.close()
        pool.join()
    finally:
        pool.terminate()


@check
def multiprocessing_queue_round_trip():
    ctx = _fork_context()
    q_in, q_out = ctx.Queue(), ctx.Queue()
    p = ctx.Process(target=_echo_from_queue, args=(q_in, q_out))
    p.start()
    q_in.put({"x": [1, 2, 3]})
    assert q_out.get(timeout=30) == ("echo", {"x": [1, 2, 3]})
    p.join(30)
    assert p.exitcode == 0, p.exitcode


@dynamic_only("multiprocessing.Value is in multiprocessing.sharedctypes, which imports ctypes (dlopen)")
def multiprocessing_lock_and_value():
    ctx = _fork_context()
    lock = ctx.Lock()
    counter = ctx.Value("i", 0, lock=False)
    procs = [ctx.Process(target=_increment, args=(counter, lock, 500)) for _ in range(2)]
    for p in procs:
        p.start()
    for p in procs:
        p.join(60)
    assert [p.exitcode for p in procs] == [0, 0] and counter.value == 1000, counter.value


@check
def multiprocessing_shared_memory():
    import os
    from multiprocessing import shared_memory
    shm = shared_memory.SharedMemory(create=True, size=4096)
    try:
        assert os.path.exists("/dev/shm/" + shm.name.lstrip("/")), shm.name
        shm.buf[:5] = b"xxxxx"
        p = _fork_context().Process(target=_write_shared_memory, args=(shm.name,))
        p.start()
        p.join(30)
        assert p.exitcode == 0 and bytes(shm.buf[:5]) == b"child", (p.exitcode, bytes(shm.buf[:5]))
    finally:
        shm.close()
        shm.unlink()


@check
def process_pool_executor_map():
    from concurrent.futures import ProcessPoolExecutor
    with ProcessPoolExecutor(2, mp_context=_fork_context()) as ex:
        assert list(ex.map(_square, range(10), timeout=60)) == [x * x for x in range(10)]


def main():
    failures = 0
    for fn in CHECKS:
        try:
            fn()
        except BaseException as e:
            failures += 1
            print(f"SMOKE FAIL {fn.__name__}: {type(e).__name__}: {e}")
            traceback.print_exc(limit=4, file=sys.stdout)
    sys.stdout.flush()
    for name, reason in SKIPPED:
        print(f"smoke: skipped {name}: {reason}")
    print(f"smoke: {sys.executable} ({KIND}), {len(CHECKS)} checks")
    if failures:
        print(f"smoke: {failures} of {len(CHECKS)} checks failed")
    else:
        print("PYTHON_SMOKE_OK")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
