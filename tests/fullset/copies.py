#!/usr/bin/env python3
# Name:         copies.py
# Description:  The control of tools/fullset_copies.py's check (#300), with no saturn-fullset needed: a tree made of the
#               copies themselves must pass, and the same tree with one byte changed, with a file missing, or with no
#               saturn-fullset marks must not.
# Version:      0.1.0
# Created:      21-12-2026
# Modified:     21-12-2026
# Author:       Sebastian Toyos
#
#     py tests/fullset/copies.py <work dir>
#
# Exit 0 when every case gives the exit it must, 1 otherwise (each case is printed).

import importlib.util
import pathlib
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools" / "fullset_copies.py"


def load_files():
	spec = importlib.util.spec_from_file_location("fullset_copies", SCRIPT)
	mod = importlib.util.module_from_spec(spec)
	spec.loader.exec_module(mod)
	return mod.FILES, mod.COPIES


def make_tree(tree, files, copies):
	if tree.exists():
		shutil.rmtree(tree)
	for rel in files:
		(tree / rel).parent.mkdir(parents=True, exist_ok=True)
		shutil.copyfile(copies / rel, tree / rel)
	(tree / "sdk").mkdir(parents=True, exist_ok=True)
	(tree / "sdk" / "CMakeLists.txt").write_text("# a saturn-fullset tree's mark\n", encoding="utf-8")


def run(tree):
	return subprocess.run([sys.executable, str(SCRIPT), "check", str(tree)], capture_output=True, text=True).returncode


def main(argv):
	if len(argv) != 2:
		sys.stderr.write("usage: py tests/fullset/copies.py <work dir>\n")
		return 2
	work = pathlib.Path(argv[1]).resolve()
	files, copies = load_files()
	cases = []

	tree = work / "same"
	make_tree(tree, files, copies)
	cases.append(("the copies themselves", run(tree), 0))

	tree = work / "byte"
	make_tree(tree, files, copies)
	victim = tree / files[-1]
	data = bytearray(victim.read_bytes())
	data[len(data) // 2] ^= 0x01
	victim.write_bytes(bytes(data))
	cases.append(("one byte changed in %s" % files[-1], run(tree), 1))

	tree = work / "missing"
	make_tree(tree, files, copies)
	(tree / files[1]).unlink()
	cases.append(("%s missing" % files[1], run(tree), 1))

	tree = work / "not-fullset"
	make_tree(tree, files, copies)
	shutil.rmtree(tree / "sdk")
	cases.append(("no saturn-fullset marks", run(tree), 2))

	bad = 0
	for name, got, want in cases:
		ok = got == want
		bad += not ok
		print("%s %s: exit %d, must be %d" % ("PASS" if ok else "FAIL", name, got, want))
	return 1 if bad else 0


if __name__ == "__main__":
	sys.exit(main(sys.argv))
