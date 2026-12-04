#!/usr/bin/env python3
# Name:         power_on_first.py
# Description:  The machine powering on again in one process, through saturn_headless (#332): disc A powered on and
#               run some frames, then disc B powered on and run its frames in the same process (--power-on-first).
#               B's whole stdout (--trace's line every frame, audio included) and its frame hashes must be byte for
#               byte those of B in a fresh process. The control: B run twice in fresh processes must agree, or the
#               comparison means nothing.
# Version:      0.1.1
# Created:      04-12-2026
# Modified:     04-12-2026
# Author:       Sebastian Toyos
#
#     py emu/tests/compare/power_on_first.py --headless <exe> --bios <file> --first-frames <n> --frames <n>
#         --out <dir> <disc A> <disc B>
#
# Exit: 0 B after A identical to B fresh, 1 it differs or the control does, 2 a program failed or a usage error.

import argparse
import os
import subprocess
import sys
import time


def run(cmd, label):
	start = time.monotonic()
	p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
	print("  %6.1f s  %s" % (time.monotonic() - start, label))
	if p.returncode != 0:
		print("FAIL run: %s: exit %d" % (" ".join(cmd), p.returncode))
		for line in p.stderr.decode("utf-8", "replace").splitlines()[-20:]:
			print("    " + line)
		return None
	return p.stdout


def read_bytes(path):
	with open(path, "rb") as f:
		return f.read()


def first_difference(a, b):
	la, lb = a.decode("utf-8", "replace").splitlines(), b.decode("utf-8", "replace").splitlines()
	for i, (x, y) in enumerate(zip(la, lb)):
		if x != y:
			return "from line %d: %s against %s" % (i + 1, x[:160], y[:160])
	return "%d lines against %d" % (len(la), len(lb))


def main(argv):
	ap = argparse.ArgumentParser(description="saturn_headless powering on again in one process (#332)")
	ap.add_argument("--headless", required=True)
	ap.add_argument("--bios", required=True)
	ap.add_argument("--first-frames", required=True, type=int)
	ap.add_argument("--frames", required=True, type=int)
	ap.add_argument("--out", required=True)
	ap.add_argument("first")
	ap.add_argument("second")
	args = ap.parse_args(argv[1:])
	# Windows' CreateProcess does not find a program given as a relative path with '/' (WinError 2), which the joint
	# run passes: the path is made absolute here, as on Linux and macOS it already works either way.
	args.headless = os.path.abspath(args.headless)
	if args.frames < 1 or args.first_frames < 1:
		sys.stderr.write("power_on_first.py: positive frame counts\n")
		return 2
	os.makedirs(args.out, exist_ok=True)
	out = lambda f: os.path.join(args.out, f)
	base = [args.headless, args.second, str(args.frames), args.bios, "--trace"]
	runs = {}
	for k, extra, label in (("fresh_a", [], "B fresh (a)"), ("fresh_b", [], "B fresh (b)"),
			("after", ["--power-on-first", "%s:%d" % (args.first, args.first_frames)], "B after A")):
		hashes = out(k + ".hashes")
		stdout = run(base + ["--frame-hashes", hashes] + extra, label)
		if stdout is None or not os.path.isfile(hashes):
			return 2
		with open(out(k + ".trace"), "wb") as f:
			f.write(stdout)
		runs[k] = (stdout, read_bytes(hashes))
	failed = 0
	for k, what in (("fresh_b", "control: B fresh twice"), ("after", "B after A against B fresh")):
		for i, name in ((0, "trace"), (1, "frame hashes")):
			a, b = runs[k][i], runs["fresh_a"][i]
			if a != b:
				print("FAIL %s: %s differ %s" % (what, name, first_difference(a, b)))
				failed += 1
			else:
				print("ok   %s: %s identical (%d lines, %d bytes)" % (what, name, len(a.splitlines()), len(a)))
	if not runs["fresh_a"][0].strip() or not runs["fresh_a"][1].strip():
		print("FAIL: the fresh run printed no trace or wrote no frame hashes")
		failed += 1
	print("%s: %d failed" % ("FAIL" if failed else "PASS", failed))
	return 1 if failed else 0


if __name__ == "__main__":
	sys.exit(main(sys.argv))
