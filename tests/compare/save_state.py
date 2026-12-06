#!/usr/bin/env python3
#
#    Name:         save_state.py
#    Description:  #264's measure of the save state: a run saved at frame N and a run loaded from that state give,
#                  from frame N on, the same frame hashes as the run that never stopped, and the same whole machine
#                  at the end (its state, byte for byte). The control: the run that never stopped, twice.
#    Version:      0.2.0
#    Created:      29-11-2026
#    Modified:     29-11-2026
#    Author:       Sebastian Toyos
#
#    py emu/tests/compare/save_state.py <chevoz_headless or chevoz> <bios> <work dir> <frame N> <frames> <disc>...
#
# Each disc is run four times by the program given (chevoz_headless, or chevoz's --frames run: both take the same
# options):
#   A   <frames> frames, --frame-hashes, --save-state N         (the run that never stopped, saving at N)
#   A2  the same again                                          (the control: two runs that never stopped agree)
#   E   <frames> frames, --save-state <frames>                  (the uninterrupted machine's state at the end)
#   B   --load-state of A's state, to <frames>, --frame-hashes, --save-state <frames>
# Pass: A == A2 (else the measure means nothing), B's lines == A's lines past N, and B's final state == E's.

import os
import struct
import subprocess
import sys

# chevoz's --save-state writes a slot file (app/state_slots.h): this magic, then the date it was saved, 8 bytes.
SLOT_MAGIC = b"SATSLOT1"
SLOT_DATE_BYTES = struct.calcsize("<q")


# A saved file without a slot's date, the host's clock and not the machine's: two runs a second apart differ there
# and nowhere else. Everything after it is compared: the frame number, the thumbnail, the whole machine.
def saved(path):
	with open(path, "rb") as f:
		data = f.read()
	if data.startswith(SLOT_MAGIC):
		return data[len(SLOT_MAGIC) + SLOT_DATE_BYTES:]
	return data


# How two saved files differ, for the line that reports it.
def difference(a, b):
	if len(a) != len(b):
		return "%d and %d bytes" % (len(a), len(b))
	apart = [i for i in range(len(a)) if a[i] != b[i]]
	return "%d bytes, the first at %d" % (len(apart), apart[0])


def run(program, disc, frames, bios, options, log):
	cmd = [program] + (["--bios", bios, "--disc", disc, "--frames", str(frames)] if os.path.basename(program).lower().startswith("chevoz.") or os.path.basename(program) == "chevoz" else [disc, str(frames), bios]) + options
	with open(log, "w", encoding="utf-8", errors="replace") as out:
		code = subprocess.run(cmd, stdout=out, stderr=subprocess.STDOUT).returncode
	return code


def lines(path):
	with open(path, encoding="utf-8") as f:
		return [l.rstrip("\n") for l in f]


def check_disc(program, bios, work, n, frames, disc):
	name = os.path.basename(disc.rstrip("/\\"))
	d = os.path.join(work, "".join(c if c.isalnum() else "_" for c in name))
	os.makedirs(d, exist_ok=True)
	p = lambda f: os.path.join(d, f)
	steps = [
		("A", ["--frame-hashes", p("a.txt"), "--save-state", "%d:%s" % (n, p("n.state"))]),
		("A2", ["--frame-hashes", p("a2.txt"), "--save-state", "%d:%s" % (n, p("n2.state"))]),
		("E", ["--frame-hashes", p("e.txt"), "--save-state", "%d:%s" % (frames, p("end-a.state"))]),
		("B", ["--frame-hashes", p("b.txt"), "--load-state", p("n.state"), "--save-state", "%d:%s" % (frames, p("end-b.state"))]),
	]
	for label, options in steps:
		code = run(program, disc, frames, bios, options, p(label + ".log"))
		if code != 0:
			return "%s: run %s exited %d (see %s)" % (name, label, code, p(label + ".log"))
	a, a2, b = lines(p("a.txt")), lines(p("a2.txt")), lines(p("b.txt"))
	if a != a2:
		return "%s: CONTROL FAILED: the frames of two runs that never stopped differ" % name
	n1, n2 = saved(p("n.state")), saved(p("n2.state"))
	if n1 != n2:
		return "%s: CONTROL FAILED: the same frames, but the states of two runs that never stopped differ (%s)" % (name, difference(n1, n2))
	after = [l for l in a if int(l.split()[0]) > n]
	if len(after) != frames - n:
		return "%s: A has %d lines past %d, expected %d" % (name, len(after), n, frames - n)
	if b != after:
		first = next((i for i, (x, y) in enumerate(zip(after, b)) if x != y), min(len(after), len(b)))
		return "%s: FAIL: the loaded run's hashes part at line %d (A: %s, B: %s)" % (name, first, after[first] if first < len(after) else "-", b[first] if first < len(b) else "-")
	end_a, end_b = saved(p("end-a.state")), saved(p("end-b.state"))
	if end_a != end_b:
		return "%s: FAIL: same frames, but the machine at frame %d differs (end-a.state vs end-b.state: %s)" % (name, frames, difference(end_a, end_b))
	changed = len(set(l.split()[1] for l in after))
	return "%s: ok: %d frames from %d the same (%d different pictures), the state at %d byte for byte (%d bytes)" % (
		name, len(b), n + 1, changed, frames, os.path.getsize(p("end-b.state")))


def main(argv):
	if len(argv) < 7:
		sys.stderr.write("usage: py save_state.py <chevoz_headless or chevoz> <bios> <work dir> <frame N> <frames> <disc>...\n")
		return 2
	program, bios, work = os.path.abspath(argv[1]), os.path.abspath(argv[2]), os.path.abspath(argv[3])
	n, frames = int(argv[4]), int(argv[5])
	failed = 0
	for disc in argv[6:]:
		result = check_disc(program, bios, work, n, frames, os.path.abspath(disc))
		print(result, flush=True)
		if ": ok:" not in result:
			failed += 1
	return 1 if failed else 0


if __name__ == "__main__":
	sys.exit(main(sys.argv))
