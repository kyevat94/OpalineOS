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
    the ctypes checks use. The ctypes package itself is not installed while python3 is static: its
    import runs PyDLL(None), which needs dlopen (stage E7.4). Structure and Union need it too (their
    layout is computed by ctypes._layout), so they are not checked yet."""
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
    print(f"smoke: {sys.executable} ({KIND}), {len(CHECKS)} checks")
    if failures:
        print(f"smoke: {failures} of {len(CHECKS)} checks failed")
    else:
        print("PYTHON_SMOKE_OK")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
