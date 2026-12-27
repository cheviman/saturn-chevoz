"""
 *    Name:         load_state.py
 *    Description:  #266's measure: the MCP's load_state, over chevoz_headless --mcp. A state saved at frame N is
 *                  loaded into a fresh machine, `reps` times, and saved again: the machine's sha-256 must be the
 *                  file's. The control: the state of a frame later gives another sha-256. --other names a second
 *                  headless (the code before a change) that must load the same file into the same machine, and
 *                  --budget-ms the most the median load may take. Each load is timed, as the client sees it.
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
"""

import argparse
import hashlib
import os
import statistics
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mcp

# The machines the steps below talk to: set once in run, read by start and loaded.
work = None
bios = None
disc = None


def start(headless, name):
	"""A connected machine whose stdout goes to work/name.log."""
	c = mcp.Client(headless, os.path.join(work, name + ".log"), ["--files", os.path.commonpath([work, bios, disc])])
	c.request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
		"clientInfo": {"name": "load_state.py", "version": "0.1.0"}})
	return c


def new_path(name):
	"""A path the server will write: save_state refuses a file that is already there."""
	path = os.path.join(work, name)
	if os.path.exists(path):
		os.remove(path)
	return path


def make_states(headless, frames):
	"""at.state at frame N and later.state at frame N+1, as the headless itself saves them."""
	c = start(headless, "states")
	c.data("load", {"bios": bios, "disc": disc})
	c.data("run", {"frames": frames})
	at = new_path("at.state")
	c.data("save_state", {"file": at})
	c.data("run", {"frames": 1})
	later = new_path("later.state")
	c.data("save_state", {"file": later})
	c.close()
	return at, later


def loaded(h, state, expected, name, reps):
	"""The sha-256 of the machine after load_state, and the load's time over reps."""
	c = start(h, name)
	try:
		c.data("load", {"bios": bios, "disc": disc})
		ms = []
		for _ in range(reps):
			t0 = time.perf_counter()
			answer = c.data("load_state", {"file": state})
			ms.append((time.perf_counter() - t0) * 1000.0)
			mcp.check(answer["frame"] == expected, "load_state of %s lands on frame %d" % (os.path.basename(state), expected),
				"frame %s" % answer["frame"])
		path = new_path(name + ".state")
		c.data("save_state", {"file": path})
		with open(path, "rb") as f:
			sha = hashlib.sha256(f.read()).hexdigest()
		return sha, statistics.median(ms), ms
	finally:
		c.close()


def print_time(what, median, ms):
	"""What a load of that state took, in the measure's words."""
	print("%s: median %.1f ms over %d (min %.1f, max %.1f)" % (what, median, len(ms), min(ms), max(ms)))


def run(options):
	global work, bios, disc
	headless = options.headless
	work = os.path.abspath(options.work)
	os.makedirs(work, exist_ok=True)
	synthetic = options.bios is None and options.disc is None
	if synthetic:
		bios = os.path.join(work, "count-rom.bin")
		with open(bios, "wb") as f:
			f.write(mcp.boot_rom())
		disc = os.path.join(work, "empty.cd")
		mcp.disc_folder(disc)
	else:
		bios, disc = os.path.abspath(options.bios), os.path.abspath(options.disc)
	frames = options.frames
	reps = options.reps

	at, later = make_states(headless, frames)
	with open(at, "rb") as f:
		at_bytes = f.read()
	print("at.state: %d bytes at frame %d" % (len(at_bytes), frames))

	new, median, ms = loaded(headless, at, frames, "new", reps)
	mcp.check(new == hashlib.sha256(at_bytes).hexdigest(), "the machine after load_state is the state file, byte for byte",
		"%s against %s" % (new, hashlib.sha256(at_bytes).hexdigest()))
	print_time("load_state of %d bytes" % len(at_bytes), median, ms)

	later_sha, later_median, later_ms = loaded(headless, later, frames + 1, "later", reps)
	mcp.check(later_sha != new, "control: a state a frame later gives another sha-256",
		"both are %s" % new)
	print_time("control, load_state of the later state", later_median, later_ms)

	if options.other is not None:
		other, other_median, other_ms = loaded(os.path.abspath(options.other), at, frames, "other", reps)
		mcp.check(other == new, "the other headless loads the same file into the same machine: sha-256 %s" % new,
			"the other gives %s" % other)
		print_time("the other headless, load_state of %d bytes" % len(at_bytes), other_median, other_ms)

	if options.budget_ms is not None:
		mcp.check(median <= options.budget_ms, "load_state takes at most %g ms" % options.budget_ms,
			"the median is %.1f ms" % median)


def main():
	parser = argparse.ArgumentParser(description="#266's measure: determinism of the MCP tool load_state.")
	parser.add_argument("headless")
	parser.add_argument("work")
	parser.add_argument("--bios")
	parser.add_argument("--disc")
	parser.add_argument("--frames", type=int, default=60)
	parser.add_argument("--reps", type=int, default=7)
	parser.add_argument("--budget-ms", type=float)
	parser.add_argument("--other")
	options = parser.parse_args()
	if (options.bios is None) != (options.disc is None):
		parser.error("--bios and --disc go together")
	try:
		run(options)
	except mcp.Failure as f:
		print("FAIL " + str(f))
		return 1
	print("PASS")
	return 0


if __name__ == "__main__":
	sys.exit(main())
