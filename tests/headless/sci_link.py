#!/usr/bin/env python3
"""
Name:         sci_link.py
Description:  Two chevoz_headless joined by --sci-link (#348) exchange a block both ways on each SH-2's SCI: each CPU of
              sci/program.c sends its own block while it takes the other side's, then sends back what it took, so
              --sci-out has both. The pair run twice gives the same lines, cycles included. Control: alone, a side takes
              nothing.
Version:      0.1.0
Created:      26-12-2026
Modified:     26-12-2026
Author:       Sebastian Toyos

Usage: sci_link.py <chevoz_headless> <sh2eb-elf-gcc> <sh2eb-elf-objcopy> <work folder>
"""

import subprocess
import sys
from pathlib import Path

import sci_common as sci

BLOCK = 64
FRAMES = 30    # two blocks of 64 characters at 9600 bit/s are under 8 frames


def block(side, cpu):
	return bytes((i * 7 + side * 64 + cpu * 128 + 1) & 0xFF for i in range(BLOCK))


def pair(headless, disc, roms, work, tag):
	outs = [work / ("%s-%d.out" % (tag, side)) for side in (0, 1)]
	first = subprocess.Popen(sci.command(headless, disc, roms[0], FRAMES, "--sci-link", "listen:0", "--sci-out", outs[0]),
		stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True, errors="replace")
	second = None
	try:
		said = []
		for line in first.stderr:
			said.append(line)
			if line.startswith("SCI: link listening"):
				break
		else:
			raise RuntimeError("no port: " + "".join(said[-20:]))
		port = int(said[-1].rsplit(":", 1)[1])
		second = subprocess.Popen(sci.command(headless, disc, roms[1], FRAMES, "--sci-link", "connect:%d" % port,
			"--sci-out", outs[1]), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
		first.communicate(timeout=240)
		second.wait(240)
		if first.returncode != 0 or second.returncode != 0:
			raise RuntimeError("the pair ended with %d and %d" % (first.returncode, second.returncode))
	finally:
		for proc in (first, second):
			if proc is not None and proc.poll() is None:
				proc.kill()
				proc.wait()
	return [sci.sci_out(out) for out in outs]


def main():
	headless, gcc, objcopy, work = sys.argv[1], sys.argv[2], sys.argv[3], Path(sys.argv[4])
	disc = sci.empty_disc(work)
	roms = [sci.build(gcc, objcopy, work, "side%d" % side, "BLOCK=%d" % side) for side in (0, 1)]
	got = pair(headless, disc, roms, work, "pair")
	for side in (0, 1):
		for cpu, name in ((0, "master"), (1, "slave")):
			text = sci.text_of(got[side][name])
			sci.check(text == block(side, cpu) + block(1 - side, cpu), "side%d_%s_takes_the_other's_block" % (side, name),
				"%d bytes" % len(text))
	sci.check(pair(headless, disc, roms, work, "again") == got, "the_pair_repeats_exactly")
	alone = work / "alone.out"
	sci.run(headless, disc, roms[0], FRAMES, "--sci-out", alone)
	sci.check(sci.text_of(sci.sci_out(alone)["master"]) == block(0, 0), "control_alone_nothing_comes")
	return 1 if sci.failures else 0


if __name__ == "__main__":
	sys.exit(main())
