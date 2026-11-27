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
    if failures:
        print(f"smoke: {failures} of {len(CHECKS)} checks failed")
    else:
        print("PYTHON_SMOKE_OK")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
