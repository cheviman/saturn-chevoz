#!/usr/bin/env python3
"""
Name:         tests_needed.py
Description:  Runs only the ctests whose inputs changed since they last passed. A test's inputs are the programs it
              runs, its script with the modules and data files it names, and its arguments; their SHA-256 is its key, and
              a key that passed once is not run again. A program is compared by what it executes: the linker's date,
              checksum and debug records are left out, so a rebuild with no change of code gives the same key.
              What can't be told runs: a test with no program of the build (it reads the source tree), one whose
              program is missing, and any with --all.
Version:      0.1.0
Created:      30-12-2026
Modified:     30-12-2026
Author:       Sebastian Toyos

    py tools/tests_needed.py <build>                    what would run and why, nothing run
    py tools/tests_needed.py <build> --run [-j N]       runs it and keeps the keys that passed
    py tools/tests_needed.py <build> --adopt <ctest.log>    keeps the keys of the tests that log says passed (its build
                                                        must be the one the log is of)
        [--ctest PATH] [--record FILE] [--not-in-ci] [--all]

--not-in-ci keeps to the tests GitHub's CI doesn't have (they need the SH-2 toolchain): the CI runs the others on the
three systems at every push, so Linux and macOS need only these by hand. The record is <build>/../tests_passed.json
unless --record names one; one record can serve several trees, since a key doesn't name the tree.
"""
import argparse
import hashlib
import json
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

TOOL_WORDS = ("elf-gcc", "elf-as", "elf-objcopy", "elf-ld", "elf-objdump", "elf-nm")
PASSED = re.compile(r"Test\s+#\d+: (\S+) \.*\s*Passed")
DATA = {".txt", ".cases", ".chd", ".s", ".c", ".ld", ".json", ".bin"}


def program_bytes(path):
    """A program's bytes without what changes at each link of the same code (PE); any other file, as it is."""
    b = bytearray(path.read_bytes())
    if b[:2] != b"MZ":
        return bytes(b)
    pe = struct.unpack_from("<I", b, 60)[0]
    count, opt_size = struct.unpack_from("<H", b, pe + 6)[0], struct.unpack_from("<H", b, pe + 20)[0]
    opt = pe + 24
    dirs = opt + (112 if struct.unpack_from("<H", b, opt)[0] == 0x20B else 96)
    sections = [struct.unpack_from("<IIII", b, opt + opt_size + 40 * i + 8) for i in range(count)]

    def offset(rva):
        for size, va, raw_size, raw in sections:
            if va <= rva < va + max(size, raw_size):
                return rva - va + raw
        return None

    b[pe + 8:pe + 12] = bytes(4)        # the header's date
    b[opt + 64:opt + 68] = bytes(4)     # the checksum
    export = offset(struct.unpack_from("<I", b, dirs)[0]) if struct.unpack_from("<I", b, dirs)[0] else None
    if export is not None:
        b[export + 4:export + 8] = bytes(4)
    rva, size = struct.unpack_from("<II", b, dirs + 8 * 6)
    if rva and offset(rva) is not None:
        at = offset(rva)
        for e in range(at, at + size, 28):
            data_size, _, raw = struct.unpack_from("<III", b, e + 16)
            b[raw:raw + data_size] = bytes(data_size)
            b[e:e + 28] = bytes(28)
    return bytes(b)


class Inputs:
    def __init__(self, build, source):
        self.build, self.source, self.files, self.newest = build, source, {}, {}
        self.data = [p for p in (source / "tests").rglob("*") if p.suffix in DATA and p.is_file()]
        self.data += [p for p in (source / "third_party" / "saturn-fullset").rglob("*") if p.suffix in DATA and p.is_file()]

    def read(self, p):
        if p not in self.files:
            b = program_bytes(p)
            self.files[p] = (hashlib.sha256(b).hexdigest(), b)
        return self.files[p]

    def script(self, p, seen):
        """A script and the modules beside it that it imports."""
        if p in seen or not p.is_file():
            return seen
        seen.add(p)
        for m in re.findall(r"^\s*(?:from|import)\s+(\w+)", p.read_text(encoding="utf-8", errors="replace"), re.M):
            for d in (p.parent, self.source / "tests" / "headless", self.source / "tests" / "compare", self.source / "tools"):
                self.script(d / f"{m}.py", seen)
        return seen

    def key(self, test):
        """(the key, None), or (None, why it can't be told)."""
        words, used, has_program = [], set(), False
        for w in test.get("command", []):
            p = Path(w)
            if p.is_absolute() and p.is_file():
                inside = self.build in p.parents
                if p.suffix == ".py":
                    used |= self.script(p, set())
                elif inside or self.source in p.parents:
                    used.add(p)
                    has_program |= inside and p.suffix.lower() in ("", ".exe", ".dll", ".so", ".dylib", ".bin")
                words.append(p.name)
            elif p.is_absolute():
                words.append(p.name)
            else:
                words.append(w)
        if not has_program:
            return None, "it runs no program of the build"
        # The programs beside chevoz_headless that a script or a test starts by name.
        texts = [self.read(p)[1] for p in used]
        for p in self.data:
            if any(p.name.encode() in t for t in texts):
                used.add(p)
        self.newest[test["name"]] = max(p.stat().st_mtime for p in used)
        h = hashlib.sha256("\0".join([test["name"], sys.platform] + words).encode())
        for p in sorted(used, key=lambda q: q.name):
            h.update(f"\0{p.name}={self.read(p)[0]}".encode())
        return h.hexdigest(), None


def main():
    a = argparse.ArgumentParser(description="Runs only the ctests whose inputs changed since they last passed.")
    a.add_argument("build", type=Path)
    a.add_argument("--run", action="store_true")
    a.add_argument("--adopt", type=Path)
    a.add_argument("--all", action="store_true")
    a.add_argument("--not-in-ci", action="store_true")
    a.add_argument("--ctest", default="ctest")
    a.add_argument("--record", type=Path)
    a.add_argument("-j", type=int, default=4)
    o = a.parse_args()
    build = o.build.resolve()
    source = Path(re.search(r"^CMAKE_HOME_DIRECTORY:\w+=(.*)$", (build / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace"), re.M)[1])
    record = o.record or build.parent / "tests_passed.json"
    passed = json.loads(record.read_text(encoding="utf-8")) if record.is_file() else {}
    listing = subprocess.run([o.ctest, "--test-dir", str(build), "--show-only=json-v1"], capture_output=True, text=True,
                             encoding="utf-8", stdin=subprocess.DEVNULL, timeout=60, check=True).stdout
    tests = json.loads(listing)["tests"]
    if o.not_in_ci:
        tests = [t for t in tests if any(w in x for x in t.get("command", []) for w in TOOL_WORDS)
                 or any("firmware" in x for x in t.get("command", []))]
    inputs = Inputs(build, source)
    keys, run, why = {}, [], {}
    for t in tests:
        n = t["name"]
        try:
            keys[n], reason = inputs.key(t)
        except OSError as e:
            keys[n], reason = None, f"can't read it: {e}"
        if o.all or keys[n] is None or keys[n] not in passed:
            run.append(n)
            why[n] = "--all" if o.all else reason or "an input changed, or it never passed here"

    def keep(names):
        for n in names:
            if keys.get(n):
                passed[keys[n]] = n
        record.write_text(json.dumps(passed, indent=0, sort_keys=True), encoding="utf-8")

    if o.adopt:
        # A file changed after the log was written isn't the one that passed.
        when = o.adopt.stat().st_mtime
        ok = [n for n in PASSED.findall(o.adopt.read_text(encoding="utf-8", errors="replace")) if keys.get(n)]
        late = [n for n in ok if inputs.newest[n] > when]
        keep([n for n in ok if n not in late])
        print(f"{len(ok) - len(late)} tests taken as passed from {o.adopt}, {len(late)} left out: an input is newer than the log")
        return 0
    print(f"{len(run)} of {len(tests)} tests to run, {len(tests) - len(run)} unchanged since they passed")
    if not o.run:
        for n in run:
            print(f"  {n}: {why[n]}")
        return 0
    if not run:
        return 0
    with tempfile.TemporaryDirectory() as d:
        # A regular expression by pieces: Windows' command line ends at 32,767 characters, and a name is under 40.
        log, code = "", 0
        r = subprocess.run([o.ctest, "--test-dir", str(build), "-j", str(o.j), "--output-on-failure", "-R", "^(" + "|".join(run) + ")$"],
                           capture_output=True, text=True, encoding="utf-8", errors="replace", stdin=subprocess.DEVNULL, cwd=d)
        log, code = r.stdout + r.stderr, r.returncode
    ok = PASSED.findall(log)
    keep(ok)
    print("\n".join(log.splitlines()[-12:]) if code == 0 else log[-6000:])
    print(f"{len(ok)} passed and kept, {len(run) - len(ok)} did not")
    return code


if __name__ == "__main__":
    sys.exit(main())
