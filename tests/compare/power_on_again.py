#!/usr/bin/env python3
# Name:         power_on_again.py
# Description:  The machine powering on again in one process (#332): saturn runs the discs one after another on one
#               CoreThread, then the first one again, and every run must give byte for byte what that disc gives
#               alone in a fresh process: its frame hashes, and the machine's state at its last frame (the CPUs, the
#               memories, the clock: saturn_headless --trace's fields). The fresh process is the reference, and its
#               control is the same disc run twice in fresh processes, which must agree.
# Version:      0.1.1
# Created:      29-11-2026
# Modified:     04-12-2026
# Author:       Sebastian Toyos
#
#     py emu/tests/compare/power_on_again.py --saturn <exe> --headless <exe> --bios <file> --frames <n> --out <dir>
#         <disc> <disc> [<disc>...]
#
# Exit: 0 every run identical to its fresh one, 1 a run or a control differs, 2 a program failed or a usage error.

import argparse
import os
import subprocess
import sys
import time

END_CUT = " an="	# the trace line's audio fields start here: saturn's end state stops before them


class RunFailed(Exception):
	pass


def name_of(disc):
	return os.path.basename(disc.rstrip("/\\"))


def command(program, args):
	# A .py stands for a program (the self-test's stand-ins): run it with this Python.
	if program.endswith(".py"):
		return [sys.executable, program] + args
	return [program] + args


def run(program, args, label, must_exist):
	cmd = command(program, args)
	start = time.monotonic()
	p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
	print("  %6.1f s  %s" % (time.monotonic() - start, label))
	missing = [f for f in must_exist if not os.path.isfile(f)]
	if p.returncode != 0 or missing:
		print("FAIL run: %s: exit %d%s" % (" ".join(cmd), p.returncode, (", missing " + ", ".join(missing)) if missing else ""))
		for line in p.stderr.decode("utf-8", "replace").splitlines()[-20:]:
			print("    " + line)
		raise RunFailed()
	return p.stdout.decode("utf-8", "replace")


def trace_lines(stdout):
	# Windows writes the trace with CRLF; the lines that are the trace start with f=.
	return [l for l in stdout.replace("\r", "").split("\n") if l.startswith("f=")]


def read_bytes(path):
	with open(path, "rb") as f:
		return f.read()


def first_difference(a, b):
	la, lb = a.decode("utf-8", "replace").splitlines(), b.decode("utf-8", "replace").splitlines()
	for i, (x, y) in enumerate(zip(la, lb)):
		if x != y:
			return "from line %d: %s against %s" % (i + 1, x, y)
	return "%d lines against %d" % (len(la), len(lb))


def compare(label, hashes_path, end_line, ref):
	got, want = read_bytes(hashes_path), read_bytes(ref["hashes"])
	if got != want:
		print("FAIL %s: frame hashes differ %s" % (label, first_difference(got, want)))
		return False
	want_end = ref["trace"][-1].split(END_CUT)[0] if ref["trace"] else ""
	if end_line != want_end:
		print("FAIL %s: end state differs: %s against %s" % (label, end_line, want_end))
		return False
	print("ok   %s: %d frames identical, end state identical" % (label, len(got.splitlines())))
	return True


def main(argv):
	ap = argparse.ArgumentParser(description="saturn's machine powering on again in one process (#332)")
	ap.add_argument("--saturn", required=True)
	ap.add_argument("--headless", required=True)
	ap.add_argument("--bios", required=True)
	ap.add_argument("--frames", required=True, type=int)
	ap.add_argument("--out", required=True)
	ap.add_argument("discs", nargs="+")
	args = ap.parse_args(argv[1:])
	# Windows' CreateProcess does not find a program given as a relative path with '/' (WinError 2), which the joint
	# run passes: the path is made absolute here, as on Linux and macOS it already works either way.
	args.saturn, args.headless = os.path.abspath(args.saturn), os.path.abspath(args.headless)
	if len(args.discs) < 2 or args.frames < 1:
		sys.stderr.write("power_on_again.py: two discs at least, and a positive --frames\n")
		return 2
	os.makedirs(args.out, exist_ok=True)
	n = str(args.frames)
	out = lambda f: os.path.join(args.out, f)
	distinct = []
	for d in args.discs:
		if d not in distinct:
			distinct.append(d)
	failed = passed = 0
	refs = {}
	try:
		# 1. The reference: each disc in a fresh headless, twice; the two must agree or nothing below means anything.
		for i, disc in enumerate(distinct, 1):
			runs = []
			for k in ("a", "b"):
				hashes, trace = out("fresh_%d_%s.txt" % (i, k)), out("fresh_%d_%s.trace" % (i, k))
				lines = trace_lines(run(args.headless, [disc, n, args.bios, "--trace", "--frame-hashes", hashes],
					"headless %s (%s)" % (name_of(disc), k), [hashes]))
				with open(trace, "w", encoding="utf-8", newline="\n") as f:
					f.write("".join(l + "\n" for l in lines))
				runs.append({"hashes": hashes, "trace": lines})
			a, b = runs
			what = [w for w, same in (("hashes", read_bytes(a["hashes"]) == read_bytes(b["hashes"])), ("trace", a["trace"] == b["trace"])) if not same]
			if what or not a["trace"]:
				print("FAIL control %s: two fresh runs differ (%s), the measurement means nothing" % (name_of(disc), " and ".join(what) or "no trace"))
				failed += 1
			refs[disc] = a
		# 2. saturn alone, one disc in a fresh process: #261's equality with the headless, the start of the chain.
		for i, disc in enumerate(distinct, 1):
			hashes, end = out("alone_%d.txt" % i), out("alone_%d.end" % i)
			run(args.saturn, ["--bios", args.bios, "--frames", n, "--disc", disc, "--frame-hashes", hashes, "--end-state", end],
				"saturn alone %s" % name_of(disc), [hashes, end])
			with open(end, encoding="utf-8") as f:
				end_line = f.read().splitlines()[0] if os.path.getsize(end) else ""
			if compare("alone %s" % name_of(disc), hashes, end_line, refs[disc]):
				passed += 1
			else:
				failed += 1
		# 3. The sequence in one saturn process, the first disc again at the end: each run after another disc's.
		sequence = args.discs + [args.discs[0]]
		seq_args = ["--bios", args.bios, "--frames", n]
		files = []
		for j, disc in enumerate(sequence, 1):
			files.append(out("seq_%d.txt" % j))
			seq_args += ["--disc", disc, "--frame-hashes", files[-1]]
		seq_end = out("seq.end")
		run(args.saturn, seq_args + ["--end-state", seq_end], "saturn sequence " + ", ".join(name_of(d) for d in sequence), files + [seq_end])
		with open(seq_end, encoding="utf-8") as f:
			ends = f.read().splitlines()
		for j, disc in enumerate(sequence, 1):
			label = "seq run %d %s after %s" % (j, name_of(disc), name_of(sequence[j - 2]) if j > 1 else "nothing")
			if compare(label, files[j - 1], ends[j - 1] if j - 1 < len(ends) else "", refs[disc]):
				passed += 1
			else:
				failed += 1
	except RunFailed:
		return 2
	print("%s: %d identical, %d failed" % ("FAIL" if failed else "PASS", passed, failed))
	return 1 if failed else 0


if __name__ == "__main__":
	sys.exit(main(sys.argv))
