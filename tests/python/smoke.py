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
