"""
 *    Name:         heaps_probe.py
 *    Description:  #263's measure, on saturn-fullset's sdk/tests/heaps_probe discs: chevoz_headless --heaps against
 *                  the program's own mm_stats, which it prints over the SCI after each of its steps. Every row the
 *                  program printed has to be the record's row of that frame, and of every frame until the next step;
 *                  the block the scene leaks is listed with its size and function, the other blocks with theirs; the
 *                  control disc, which frees it, lists none from that function; and the frame hashes are the same with
 *                  and without the reader. The discs need a 4 MB RAM cartridge.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos

    python3 heaps_probe.py <chevoz_headless> <folder of the built discs> <BIOS> <work folder>
"""

import json
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mcp

FRAMES = 1100
# mm_stats_type_t's numbers as the program prints them.
HEAPS = {1: "high", 2: "low", 3: "cart"}
FIELDS = ("used", "free", "largestFree", "usedBlocks", "freeBlocks")
STEPS = 7
LEAK_BYTES = 12340
LEAK_CALLER = "scene_load_leaky"


class Failure(Exception):
	pass


def run(headless, disc, bios, frames, extra):
	cmd = [headless, disc, str(frames), bios, "--cart", "ram-4m"] + extra
	out = subprocess.run(cmd, capture_output=True, text=True)
	if out.returncode:
		raise Failure("exit %d: %s\n%s" % (out.returncode, " ".join(cmd), (out.stdout + out.stderr)[-2000:]))


def sci_lines(path):
	"""[(frame, text)] of --sci-out's characters: a line's frame is the one its end came in, numbered as
	--frame-hashes numbers them (--sci-out's own count starts at 0)."""
	lines, text = [], ""
	with open(path) as f:
		for row in f:
			fields = row.split()
			if len(fields) < 4:
				continue
			ch = chr(int(fields[3], 16))
			if ch == "\n":
				lines.append((int(fields[0]) + 1, text.strip()))
				text = ""
			else:
				text += ch
	return lines


def measure(headless, discs, bios, work, name):
	disc = os.path.join(discs, name + ".cue")
	record, sci = os.path.join(work, name + ".json"), os.path.join(work, name + ".sci")
	hashes, bare = os.path.join(work, name + ".hashes"), os.path.join(work, name + ".bare")
	elf = os.path.join(discs, name + ".elf")
	run(headless, disc, bios, FRAMES, ["--sci-out", sci, "--frame-hashes", hashes, "--heaps", record, "--heaps-elf", elf])
	run(headless, disc, bios, FRAMES, ["--frame-hashes", bare])
	with open(hashes, "rb") as a, open(bare, "rb") as b:
		if a.read() != b.read():
			raise Failure("%s: the frame hashes with the reader differ from those without it" % name)

	with open(record, encoding="utf-8") as f:
		data = json.load(f)
	rows = {row["frame"]: row for row in data["frames"]}
	printed, ended = [], False
	for frame, text in sci_lines(sci):
		words = text.split()
		if words[:1] == ["H"] and len(words) == 8:
			printed.append((frame, int(words[1]), HEAPS[int(words[2])], [int(w) for w in words[3:]]))
		elif text == "H end":
			ended = True
	if not ended or len(printed) != STEPS * len(HEAPS):
		raise Failure("%s: the program printed %d rows and %s its end" % (name, len(printed), "got to" if ended else "not"))

	compared = 0
	for frame, step, heap, figures in printed:
		# From the row's frame to the next step's work, the heap doesn't move. That work runs a few frames before the
		# next step's first row arrives (the SCI sends behind the program): the four before it are left out.
		later = [f for f, s, _, _ in printed if s == step + 1]
		last = (min(later) - 5) if later else frame
		for at in range(frame, max(frame, last) + 1):
			got = rows[at][heap]
			if got is None or [got[k] for k in FIELDS] != figures:
				raise Failure("%s: step %d, heap %s, frame %d: mm_stats %s, the record %s" % (name, step, heap, at, figures, got))
			compared += 1
	print("ok   %s: %d rows of mm_stats equal the record's at their frames, %d frame figures" % (name, len(printed), compared))
	return data, printed


def callers(live):
	return sorted((b["heap"], b["size"], b["caller"]) for b in live)


def union(regions):
	"""The bytes of vram_map's ranges, a byte read twice counted once."""
	bytes_, reached = 0, 0
	for start, end in sorted((int(r["start"], 16), int(r["end"], 16)) for r in regions):
		bytes_ += max(0, end - max(start, reached))
		reached = max(reached, end)
	return bytes_


def through_mcp(headless, discs, bios, work, record, stop):
	"""The MCP's heaps tool over the same run: its rows and blocks are the record's, and its video figures are what
	vram_map (#262) gives at that point."""
	disc = os.path.join(discs, "heaps_probe.cue")
	client = mcp.Client(headless, os.path.join(work, "heaps_mcp.log"), ["--files", os.path.commonpath([os.path.abspath(p) for p in (work, bios, discs)])])
	try:
		client.tool("load", {"bios": bios, "disc": disc, "cart": "ram-4m"})
		elf = os.path.join(discs, "heaps_probe.elf")
		client.data("heaps", {"elf": elf})
		done = 0
		while done < stop - 1:
			step = min(100, stop - 1 - done)
			client.data("heaps", {"elf": elf, "frames": step})
			done += step
		answer = client.data("heaps", {"elf": elf, "frames": 1, "video": True})
		row = answer["frames"][-1]
		for memory, name in (("vdp1-vram", "vdp1Vram"), ("vdp2-vram", "vdp2Vram"), ("cram", "cram")):
			want = union(client.data("vram_map", {"memory": memory})["regions"])
			if row.pop(name) != want:
				raise Failure("MCP: %s in use is not vram_map's %d bytes" % (name, want))
		# Recorded from this call's first frame on: the probe writes no sound RAM, so the CD boot's, before, isn't counted.
		if not 0 <= row.pop("soundRam", -1) <= 0x80000:
			raise Failure("MCP: no sound RAM figure with video")
		if row != record["frames"][-1] or answer["live"] != record["live"]:
			raise Failure("MCP: heaps gives %s %s, the headless's record %s %s" % (row, answer["live"], record["frames"][-1], record["live"]))
		print("ok   the MCP's heaps gives the record's row and blocks, and vram_map's bytes in use")
	finally:
		client.close()


def main(argv):
	if len(argv) != 5:
		print(__doc__)
		return 2
	headless, discs, bios, work = argv[1:]
	os.makedirs(work, exist_ok=True)
	try:
		data, printed = measure(headless, discs, bios, work, "heaps_probe")
		leaked = [b for b in data["live"] if b["caller"] == LEAK_CALLER]
		if [(b["heap"], b["size"]) for b in leaked] != [("high", LEAK_BYTES)] or len(data["live"]) != 1:
			raise Failure("the leak: %s" % data["live"])
		print("ok   the leak is listed: %d bytes, %s, asked in frame %d" % (leaked[0]["size"], leaked[0]["caller"], leaked[0]["frame"]))

		control, _ = measure(headless, discs, bios, work, "heaps_probe_control")
		if control["live"]:
			raise Failure("the control lists blocks: %s" % control["live"])
		print("ok   control: the scene frees the block, and none is listed")

		# Every way of asking, while the blocks are alive: the run stops in the frame of step 5's first row. The SCI
		# sends a row some frames after the program made it, so step 6's work can come before step 5's last row.
		stop = min(f for f, s, _, _ in printed if s == 5)
		record = os.path.join(work, "heaps_probe_step5.json")
		run(headless, os.path.join(discs, "heaps_probe.cue"), bios, stop,
			["--heaps", record, "--heaps-elf", os.path.join(discs, "heaps_probe.elf")])
		with open(record, encoding="utf-8") as f:
			step5 = json.load(f)
		got = callers(step5["live"])
		want = sorted([
			("high", 300, "heaps_second"),       # calloc(3, 100)
			("high", 500, "heaps_second"),       # memalign(64, 500)
			("high", 5000, "heaps_third"),       # realloc
			("high", 3000, "scene_load"),
			("high", LEAK_BYTES, LEAK_CALLER),
			("low", 6000, "heaps_third"),        # lwram_realloc
			("low", 700, "scene_load"),
			("cart", 100, "heaps_third"),        # dram_cart_realloc
		])
		if got != want:
			raise Failure("the blocks alive after step 5:\n  want %s\n  got  %s" % (want, got))
		print("ok   the eight blocks alive after step 5, each with its caller")

		# The video memories every frame (the disc shows only the back screen, so little is read): the same hashes, so the maps' save and restore leave the machine as it was.
		video, hashes = os.path.join(work, "video.json"), os.path.join(work, "video.hashes")
		run(headless, os.path.join(discs, "heaps_probe.cue"), bios, stop, ["--frame-hashes", hashes, "--heaps", video,
			"--heaps-elf", os.path.join(discs, "heaps_probe.elf"), "--heaps-video", "on"])
		with open(hashes, "rb") as a, open(os.path.join(work, "heaps_probe.bare"), "rb") as b:
			if a.read().splitlines() != b.read().splitlines()[:stop]:
				raise Failure("--heaps-video: the frame hashes differ")
		with open(video, encoding="utf-8") as f:
			last = json.load(f)["frames"][-1]
		if last["vdp2Vram"] <= 0:
			raise Failure("--heaps-video: nothing read with the display on: %s" % last)
		print("ok   --heaps-video: the hashes are the same; VDP1 VRAM %(vdp1Vram)d, VDP2 VRAM %(vdp2Vram)d, colour RAM %(cram)d bytes" % last)
		through_mcp(headless, discs, bios, work, step5, stop)
	except Failure as e:
		print("FAIL %s" % e)
		return 1
	return 0


if __name__ == "__main__":
	sys.exit(main(sys.argv))
