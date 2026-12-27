"""
 *    Name:         rewind.py
 *    Description:  #6's measure: determinism of the save state and the step back, over chevoz_headless --mcp.
 *                  The uninterrupted run's pictures are checked against the headless's --frame-hashes; a
 *                  state saved at frame N is then loaded -- into the same machine, into a fresh one, and
 *                  mid-frame -- and each must replay the same frames. Stepping back one instruction or one
 *                  frame is checked against the state it came from, and a button pressed before a rewind
 *                  must still be there after it.
 *    Version:      0.1.0
 *    Created:      12-12-2026
 *    Modified:     12-12-2026
 *    Author:       Sebastian Toyos
"""

import argparse
import json
import os
import struct
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mcp

CPUS = ("master", "slave", "m68k", "scu-dsp")
# The first 64 KB of work RAM high and low and of sound RAM: where the SH-2s and the 68000 keep their data.
MEMORIES = (0x06000000, 0x00200000, 0x05A00000)
READ = 65536                        # read_memory's largest read
CHUNK = 36000                       # run's most frames
HASH_CHUNK = 3600                   # run's most frames with hashes


GAME = []   # --bios's and --disc's paths, which the server takes beside the work folder's


def start(headless, work, name):
	"""A connected machine whose stdout goes to work/name.log."""
	c = mcp.Client(headless, os.path.join(work, name + ".log"), ["--files", os.path.commonpath([work] + GAME)])
	c.request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
		"clientInfo": {"name": "rewind.py", "version": "0.1.0"}})
	return c


def run_frames(c, n):
	"""Run n frames; the server takes at most CHUNK at a time."""
	done = 0
	while done < n:
		k = min(CHUNK, n - done)
		c.data("run", {"frames": k})
		done += k


def hashed(c, n):
	"""The per-frame hashes of n frames, as the server reports them."""
	out = []
	done = 0
	while done < n:
		k = min(HASH_CHUNK, n - done)
		out += c.data("run", {"frames": k, "hashes": True})["hashes"]
		done += k
	mcp.check(len(out) == n, "the server hashed the %d frames asked for" % n, "%d came back" % len(out))
	return out


def compare(a, b, what):
	"""Every picture and every state hash of a against b's, frame by frame."""
	for i, (p, q) in enumerate(zip(a, b)):
		if p["picture"].lower() != q["picture"].lower() or p["state"].lower() != q["state"].lower():
			mcp.check(False, what, "frame %d: picture %s/%s state %s/%s" % (p["frame"], p["picture"], q["picture"], p["state"], q["state"]))
	mcp.check(True, what)


def point(c, synthetic):
	"""Where a machine stands: every processor's registers and the three memories."""
	# A processor the server does not have here answers with an error, and None says so.
	registers = {}
	for cpu in CPUS:
		try:
			registers[cpu] = c.data("registers", {"cpu": cpu})
		except mcp.Failure:
			registers[cpu] = None
	return {"cpu": registers, "memory": {a: c.read_memory(a, READ) for a in MEMORIES}}


def reference(headless, work, disc, bios, n, frames):
	"""The headless's own picture hashes, read from its --frame-hashes lines."""
	path = os.path.join(work, "reference.txt")
	with open(os.path.join(work, "reference.log"), "wb") as log:
		code = subprocess.run([headless, disc, str(n + frames), bios, "--frame-hashes", path], stdout=log, stderr=subprocess.STDOUT).returncode
	mcp.check(code == 0, "the headless runs the whole %d frames" % (n + frames), "exit code %d" % code)
	lines = {}
	with open(path, "rb") as log:
		for line in log:
			parts = line.decode("utf-8", "replace").split()
			if len(parts) == 3:
				lines[int(parts[0])] = (parts[1].lower(), parts[2])
	mcp.check(len(lines) >= frames, "the headless's log carries its picture hashes", "%d lines" % len(lines))
	return lines


def timed(f):
	"""(result, seconds) for f()."""
	start = time.perf_counter()
	result = f()
	return result, time.perf_counter() - start


def step_back_to_frame(a, times):
	"""step_back frame times times, and the machine's frame after."""
	for _ in range(times):
		a.data("step_back", {"what": "frame"})
	return a.data("status")["frame"]


def control_state(at_n, at_end, tag):
	"""at_n's bytes with the scheduler's clock taken from at_end, as a load that didn't walk that member leaves it."""
	out = bytearray(at_n)
	found = []
	for base in (at_n, at_end):
		i = base.find(tag)
		mcp.check(i >= 0 and base.find(tag, i + 1) < 0, "the scheduler's section is in each state once", repr(tag))
		found.append(i)
	# Every member before it has a fixed size, so both states have it at the same place.
	mcp.check(found[0] == found[1], "the scheduler's section is at the same place in both states", str(found))
	# The clock is the int64 the section walks first (scheduler_state.cpp).
	o = found[0] + len(tag)
	out[o:o + 8] = at_end[o:o + 8]
	return bytes(out)


def run(options):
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
		n = options.at if options.at is not None else 120
	else:
		bios, disc = os.path.abspath(options.bios), os.path.abspath(options.disc)
		GAME.extend([bios, disc])
		n = options.at if options.at is not None else 1200
	frames = options.frames

	def new_path(name):
		"""A path the server will write: save_state refuses a file that is already there."""
		path = os.path.join(work, name)
		if os.path.exists(path):
			os.remove(path)
		return path

	# 1. The headless's own hashes, the reference every run is compared against.
	lines = reference(headless, work, disc, bios, n, frames)

	# 2. One uninterrupted run: its pictures are the reference's, and it is saved at both ends.
	a = start(headless, work, "a")
	a.data("load", {"bios": bios, "disc": disc})
	run_frames(a, n)
	at_n = new_path("at-%d.state" % n)
	a.data("save_state", {"file": at_n})
	ref, secs = timed(lambda: hashed(a, frames))
	for item in ref:
		got = lines.get(item["frame"])
		mcp.check(got is not None and got[0] == item["picture"].lower() and got[1] == item["size"],
			"the uninterrupted run's pictures are --frame-hashes' (frames %d..%d)" % (n + 1, n + frames),
			"frame %d: %s/%s against %s" % (item["frame"], item["picture"], item["size"], got))
	print("MEASURE a frame run and hashed: %.1f ms" % (1000.0 * secs / frames))
	at_end = new_path("at-%d.state" % (n + frames))
	a.data("save_state", {"file": at_end})

	# 3. The state of frame N, loaded into the machine that saved it.
	a.data("load_state", {"file": at_n})
	compare(hashed(a, frames), ref, "loaded into the same machine at frame %d, frames %d..%d are the uninterrupted run's" % (n, n + 1, n + frames))

	# 4. The same state, loaded and walked into the middle of frame N by line and instruction steps.
	a.data("load_state", {"file": at_n})
	for _ in range(100):
		a.data("step", {"what": "line"})
	for _ in range(3):
		a.data("step", {"what": "master"})
	mcp.check(a.data("status")["in_frame"], "100 line steps and 3 master steps leave the machine inside frame %d" % n)
	mid = point(a, synthetic)
	compare(hashed(a, frames), ref, "held inside frame %d by line and instruction steps, the run goes on as the uninterrupted one" % n)

	# 5. The same state, into a machine that never ran: it must reach the same point and the same frames.
	b = start(headless, work, "b")
	b.data("load", {"bios": bios, "disc": disc})
	b.data("load_state", {"file": at_n})
	compare(hashed(b, frames), ref, "loaded into a fresh machine, frames %d..%d are the uninterrupted run's" % (n + 1, n + frames))
	b.data("load_state", {"file": at_n})
	for _ in range(100):
		b.data("step", {"what": "line"})
	for _ in range(3):
		b.data("step", {"what": "master"})
	mcp.check(point(b, synthetic) == mid, "a fresh machine reaches the same point inside frame %d" % n)
	compare(hashed(b, frames), ref, "a fresh machine, held inside frame %d, goes on as the uninterrupted one" % n)

	# 6. One instruction back: every processor's registers and the memories must be where the step came from.
	a.data("load_state", {"file": at_n})
	a.data("run", {"frames": 1})
	for _ in range(50):
		a.data("step", {"what": "line"})
	for cpu in CPUS:
		s = a.data("step", {"what": cpu})["stop"]
		if s["kind"] == "limit":
			print("SKIP %s: it runs no instruction here" % cpu)
			# The synthetic ROM runs all four, so a skip there is a hole in the measure; a game may not run them all.
			mcp.check(not synthetic, "%s runs an instruction on the synthetic ROM" % cpu, "it stopped at a limit")
			continue
		x = point(a, synthetic)
		y_stop = a.data("step", {"what": cpu})["stop"]
		y = point(a, synthetic)
		back, secs = timed(lambda: a.data("step_back", {"what": cpu}))
		print("MEASURE step_back %s: %.3f s" % (cpu, secs))
		mcp.check(back["stop"]["processor"] == cpu and back["stop"]["in_frame"],
			"stepping back one %s instruction stops on that processor inside the frame" % cpu, json.dumps(back["stop"])[:200])
		mcp.check(point(a, synthetic) == x, "stepping back one %s instruction lands where its step came from: every processor's registers and the memories" % cpu)
		mcp.check(a.data("step", {"what": cpu})["stop"]["pc"] == y_stop["pc"] and point(a, synthetic) == y,
			"and stepping it again lands where it did")

	# 7. One frame back: the whole state must be the one saved at the frame's start, twice over.
	a.data("load_state", {"file": at_n})
	a.data("run", {"frames": 2})
	fb = new_path("frame-start.state")
	a.data("save_state", {"file": fb})
	frame = a.data("status")["frame"]
	for _ in range(30):
		a.data("step", {"what": "line"})
	back = a.data("step_back", {"what": "frame"})
	mcp.check(not back["in_frame"] and back["frame"] == frame, "one frame back leaves the frame's start", json.dumps(back)[:200])
	one = new_path("frame-back-1.state")
	a.data("save_state", {"file": one})
	with open(fb, "rb") as f:
		first = f.read()
	with open(one, "rb") as f:
		mcp.check(f.read() == first, "from inside a frame, back to its start, the whole state")
	a.data("run", {"frames": 2})
	mcp.check(step_back_to_frame(a, 2) == frame, "two frames back leaves the frame two before")
	two = new_path("frame-back-2.state")
	a.data("save_state", {"file": two})
	with open(two, "rb") as f:
		mcp.check(f.read() == first, "two frames back, the whole state is the frame's start's")
	print("MEASURE history: %s" % json.dumps(a.data("history")))

	# 8. The control of a field dropped: a load that leaves the scheduler's clock at frame N+F's must diverge.
	with open(at_n, "rb") as f:
		at_n_bytes = f.read()
	with open(at_end, "rb") as f:
		at_end_bytes = f.read()
	tag = struct.pack("<Q", 9) + b"scheduler"
	broken = new_path("control.state")
	with open(broken, "wb") as f:
		f.write(control_state(at_n_bytes, at_end_bytes, tag))
	a.data("load_state", {"file": broken})
	try:
		got = hashed(a, frames)
	except mcp.Failure:
		got = None
	# A fault is a divergence too: the point is that the run is not the reference's any more.
	if got is None:
		differ = "its run (a fault)"
	else:
		differ = next((str(item["frame"]) for item, want in zip(got, ref)
			if item["picture"].lower() != want["picture"].lower() or item["state"].lower() != want["state"].lower()), None)
	mcp.check(differ is not None, "control: a state with the scheduler's clock left at frame %d's diverges" % (n + frames))
	print("control: the scheduler's clock left at frame %d's diverges at frame %s" % (n + frames, differ))

	# 9. A button pressed before the rewind must be there after it.
	a.data("load_state", {"file": at_n})
	f0 = n
	a.data("input", {"port": 1, "pressed": ["start"], "frame": f0 + 3})
	first = hashed(a, 10)
	step_back_to_frame(a, 9)
	mcp.check(a.data("status")["frame"] == f0 + 1, "nine frames back from %d lands on frame %d" % (f0 + 10, f0 + 1))
	again = hashed(a, 9)
	compare(again, first[1:], "a rewind over the pressed button replays it")
	# The control: the other machine with no button. The hashes are taken at each frame's end, and the button is set
	# before frame f0 + 3 begins: the first three ends (f0 + 1 to f0 + 3) are the same, the ones after must not be.
	b.data("load_state", {"file": at_n})
	plain = hashed(b, 10)
	mcp.check(all(p["state"] == q["state"] for p, q in zip(plain[:3], first[:3])),
		"control: up to the button, the run without it is the same")
	mcp.check(any(p["state"] != q["state"] for p, q in zip(plain[3:], first[3:])),
		"control: the run without the button differs in its state once it is set")
	b.close()

	code = a.close()
	mcp.check(code == 0, "the server ends when stdin does", "exit %d" % code)


def main():
	parser = argparse.ArgumentParser(description="#6's measure: determinism of the save state and the step back.")
	parser.add_argument("headless")
	parser.add_argument("work")
	parser.add_argument("--bios")
	parser.add_argument("--disc")
	parser.add_argument("--at", type=int)
	parser.add_argument("--frames", type=int, default=600)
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
