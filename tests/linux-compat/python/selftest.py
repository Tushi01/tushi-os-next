# CPython self-test for Tushi OS NEXT (SWARM2 track C).
# Run by the M6 kernel self-test as:
#   /bin/python3 /usr/share/python/selftest.py
# Real CPython (musl static, stdlib subset in
# /usr/lib/python312.zip): every area asserts exact values and
# prints its own marker; any failure raises, prints
# PYTHON-FAIL via the traceback and exits non-zero. Success
# prints PYTHON-APP-OK and exits 54 (asserted in kernel).
import sys

print("PYTHON-VERSION", sys.version.split()[0], sys.platform)
assert sys.version_info[:2] == (3, 12)

# --- core language: str/list/dict/set/classes/generators ---
s = "Tushi-" + "OS" * 3
assert s == "Tushi-OSOSOS" and s.upper().startswith("TUSHI")
assert "-".join(str(i * i) for i in range(5)) == "0-1-4-9-16"
assert f"{355 / 113:.6f}" == "3.141593"
lst = [5, 3, 9, 3, 1]
assert sorted(set(lst)) == [1, 3, 5, 9]
assert [x * 2 for x in lst if x > 2] == [10, 6, 18, 6]
d = {"a": 1, "b": 2}
d.update(c=3)
assert sum(d.values()) == 6 and d.get("zz", 42) == 42
assert {k: v * v for k, v in d.items()} == {"a": 1, "b": 4, "c": 9}


class Counter:
    def __init__(self, start=0):
        self.n = start

    def inc(self, by=1):
        self.n += by
        return self.n

    def __repr__(self):
        return f"Counter({self.n})"


class Double(Counter):
    def inc(self, by=1):
        return super().inc(by * 2)


c = Double(10)
assert c.inc() == 12 and c.inc(4) == 20 and repr(c) == "Counter(20)"


def fib(n):
    a, b = 0, 1
    for _ in range(n):
        yield a
        a, b = b, a + b


assert list(fib(10)) == [0, 1, 1, 2, 3, 5, 8, 13, 21, 34]
try:
    1 // 0
    raise AssertionError("no ZeroDivisionError")
except ZeroDivisionError:
    pass
print("PYTHON-CORE-OK")

# --- json / re ---
import json
import re

obj = {"name": "tushi", "nums": [1, 2.5, None, True], "nested": {"x": "y"}}
text = json.dumps(obj, sort_keys=True)
assert json.loads(text) == obj
assert json.loads('{"k": [1, 2]}')["k"][1] == 2
m = re.search(r"(\w+)-(\d+)", "build-31212 done")
assert m is not None and m.groups() == ("build", "31212")
assert re.sub(r"\d+", "#", "a1b22c333") == "a#b#c#"
assert re.findall(r"[aeiou]", "tushi os next") == ["u", "i", "o", "e"]
print("PYTHON-JSON-RE-OK")

# --- os/sys/io on TushiFS ---
import os
import io

assert os.environ.get("HOME") == "/home"
assert os.getuid() == 1000 and os.getpid() > 0
path = "/home/python-selftest.txt"
with open(path, "w", encoding="utf-8") as f:
    f.write("riga1\nriga2 €\n")
with open(path, "r", encoding="utf-8") as f:
    lines = f.read().splitlines()
assert lines == ["riga1", "riga2 €"], lines
assert os.path.getsize(path) == len("riga1\nriga2 €\n".encode("utf-8"))
os.rename(path, path + ".2")
assert os.path.exists(path + ".2") and not os.path.exists(path)
os.unlink(path + ".2")
buf = io.BytesIO()
buf.write(b"\x00\x01\x02")
buf.seek(1)
assert buf.read() == b"\x01\x02"
assert "selftest.py" in os.listdir("/usr/share/python")
print("PYTHON-OS-IO-OK")

# --- math / hashlib / random / datetime / collections ---
import math
import hashlib
import random
import datetime
import collections

assert math.isqrt(10**12) == 10**6
assert math.gcd(1071, 462) == 21
assert abs(math.sin(math.pi / 2) - 1.0) < 1e-12
assert hashlib.sha256(b"tushi").hexdigest() == (
    "c8667e4027653257876255e4d9d143aecc22ce3fa2383b115bb1957b10bb8de7")
assert hashlib.md5(b"abc").hexdigest() == "900150983cd24fb0d6963f7d28e17f72"
assert hashlib.sha1(b"abc").hexdigest() == (
    "a9993e364706816aba3e25717850c26c9cd0d89d")
rng = random.Random(1234)
assert [rng.randint(0, 100) for _ in range(3)] == [99, 56, 14]
dt = datetime.datetime(2026, 12, 26, 4, 9, 7)
assert dt.isoformat() == "2026-12-26T04:09:07"
assert (dt + datetime.timedelta(days=6)).day == 1
cnt = collections.Counter("tushi-os-next")
assert cnt["s"] == 2 and cnt.most_common(1)[0][1] == 2
dq = collections.deque([1, 2, 3], maxlen=3)
dq.append(4)
assert list(dq) == [2, 3, 4]
print("PYTHON-STDLIB-OK")

# --- subprocess: real fork+exec of busybox echo ---
import subprocess

out = subprocess.run(
    ["/bin/busybox", "echo", "PYTHON-SUBPROCESS-CHILD"],
    capture_output=True, text=True, timeout=20)
assert out.returncode == 0, out
assert out.stdout.strip() == "PYTHON-SUBPROCESS-CHILD", out.stdout
print("PYTHON-SUBPROCESS-OK")

print("PYTHON-APP-OK")
sys.exit(54)
