#!/usr/bin/env python3
"""
Name:         frame_align.py
Description:  What two builds of chevoz show differently on the same run, once their timelines are lined up by content:
              a change of timing moves a scene a few frames, and frame by frame everything after it differs. Each
              frame of B is matched with the frame of A with the same hash near it (within --window of the shift the
              last match had); of the runs of frames with no match, some are captured from both builds (the headless's
              --mcp), and each is compared with A's frames of its window, pixel by pixel. What is reported is what the
              nearest of them still shows differently, with a picture of the two and of where they differ.
              Written for the games comparison of a round (#305), where a fix of timing made most frames differ.
              The controls, both to report nothing: the same build as A and B (every frame must find its hash), and the
              same with --skip 5 --all, so B is A shifted a known 5 frames and pictures are compared everywhere and
              not only where the hashes differ. Both passed on Virtua Fighter 2's 3600 frames (27-12-2026: 0 frames
              unmatched; 60 frames captured under --skip, 0 differing). The shift is a relabelling of one run, not a
              boot that starts later.
Usage:        frame_align.py <headless A> <headless B> <disc> <bios> <hashes A> <hashes B> <out folder>
              The hashes are each build's --frame-hashes file of that disc and BIOS (and --input script). Each capture
              is checked against its line. A build whose MCP keeps files inside one folder (--files, #357) needs the disc,
              the BIOS and the out folder on one drive. Needs Pillow.
Version:      0.1.1
Created:      26-12-2026
Modified:     27-12-2026
Author:       Sebastian Toyos
"""
import argparse
import json
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from PIL import Image, ImageChops

# The pad's two bytes as --input gives them, a 0 a button held, from bit 7 to bit 0 (SMPC, ST-169-R1).
PAD_BYTES = {"pad1a": ("right", "left", "down", "up", "start", "a", "c", "b"), "pad1b": ("r", "x", "y", "z", "l")}


RESYNC, REACH = 8, 900


def parse_args():
	p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
	p.add_argument("exe_a")
	p.add_argument("exe_b")
	p.add_argument("disc")
	p.add_argument("bios")
	p.add_argument("hashes_a")
	p.add_argument("hashes_b")
	p.add_argument("out")
	p.add_argument("--input", help="the --input script both runs had (pad 1's two bytes only)")
	p.add_argument("--window", type=int, default=10, help="frames around the last match's shift that are looked at")
	p.add_argument("--every", type=int, default=60, help="in a run without a match, a capture every this many frames")
	p.add_argument("--skip", type=int, default=0, help="the control: B's frame f is its run's frame f + SKIP")
	p.add_argument("--all", action="store_true", help="capture every --every frames, matched or not")
	return p.parse_args()


def read_hashes(path):
	"""{frame: hash} of a --frame-hashes file."""
	with open(path, encoding="ascii") as f:
		return {int(line.split()[0]): line.split()[1] for line in f if line.strip()}


def align(a, b, window):
	"""For each frame of b: (the shift to a's frame, whether a frame with its hash is within the window). A scene that
	starts further from the last match than the window (a load that took longer) moves the shift when RESYNC frames in
	a row are A's, pictures and all, at one shift."""
	where = {}
	for frame, h in a.items():
		where.setdefault(h, []).append(frame)
	shifts, shift = {}, 0
	for frame in sorted(b):
		at = [n - frame for n in where.get(b[frame], ())]
		near = [d for d in at if abs(d - shift) <= window]
		if not near:
			run = [b.get(frame + i) for i in range(RESYNC)]
			# A still picture says nothing about where it is.
			if len(set(run)) > 2:
				near = [d for d in at if abs(d - shift) <= REACH
					and all(a.get(frame + d + i) == run[i] for i in range(RESYNC))]
		if near:
			shift = min(near, key=lambda d: (abs(d - shift), abs(d)))
		shifts[frame] = (shift, bool(near))
	return shifts


def runs_of(frames):
	runs = []
	for f in frames:
		if runs and f - runs[-1][1] <= 2:
			runs[-1][1] = f
		else:
			runs.append([f, f])
	return runs


def input_calls(path):
	"""The --input script's steps as the MCP's input calls, each set before its frame."""
	calls, held = [], {"pad1a": 0xFF, "pad1b": 0xFF}
	with open(path, encoding="utf-8") as f:
		for step in json.load(f):
			held.update({k: v for k, v in step["set"].items() if k in held})
			pressed = [name for key, names in PAD_BYTES.items() for i, name in enumerate(names)
				if not held[key] & (0x80 >> i)]
			calls.append({"port": 1, "kind": "pad", "frame": step["frame"], "pressed": pressed})
	return calls


def fnv(data):
	h = 0x811C9DC5
	for byte in data:
		h = ((h ^ byte) * 0x01000193) & 0xFFFFFFFF
	return f"{h:08x}"


def files_option(exe, args, folder):
	"""A build whose MCP keeps a client's files inside one folder (#357) is given the one that holds the disc, the BIOS
	and the pictures; an older build doesn't know the option."""
	usage = subprocess.run([exe, "--help"], capture_output=True, text=True)
	if "--files" not in usage.stdout + usage.stderr:
		return []
	try:
		return ["--files", os.path.commonpath([os.path.abspath(p) for p in (args.disc, args.bios, folder)])]
	except ValueError:
		raise SystemExit("the disc, the BIOS and the out folder have to be on one drive: the MCP's files stay in one folder")


def capture(exe, args, frames, hashes, folder, check):
	"""Screenshots of those frames of one build's run, as {frame: file}; one emulator process. The frames in `check` are
	held to their --frame-hashes line (hashing a picture here costs more than the frame does)."""
	folder.mkdir(parents=True, exist_ok=True)
	flags = getattr(subprocess, "BELOW_NORMAL_PRIORITY_CLASS", 0)
	emu = subprocess.Popen([exe, "--mcp", *files_option(exe, args, folder)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
		creationflags=flags)
	count = 0

	def call(name, arguments):
		nonlocal count
		count += 1
		message = {"jsonrpc": "2.0", "id": count, "method": "tools/call", "params": {"name": name, "arguments": arguments}}
		emu.stdin.write((json.dumps(message) + "\n").encode())
		emu.stdin.flush()
		answer = json.loads(emu.stdout.readline())["result"]
		if answer.get("isError"):
			raise SystemExit(f"{name}: {answer['content'][-1]['text']}")

	call("load", {"disc": args.disc, "bios": args.bios})
	for step in input_calls(args.input) if args.input else ():
		call("input", step)
	at, files = 0, {}
	for frame in sorted(frames):
		file = folder / f"{frame:05d}.png"
		file.unlink(missing_ok=True)
		if frame > at:
			call("run", {"frames": frame - at})
			at = frame
		call("screenshot", {"file": str(file.resolve())})
		if frame in check and (seen := fnv(Image.open(file).convert("RGBA").tobytes())) != hashes[frame]:
			raise SystemExit(f"{exe}: frame {frame} is {seen}, its --frame-hashes line says {hashes[frame]}")
		files[frame] = file
	emu.stdin.close()
	emu.wait()
	return files


def difference(one, other):
	"""(pixels that differ, their box, the mask); pictures of two sizes differ whole."""
	if one.size != other.size:
		return one.width * one.height, (0, 0) + one.size, Image.new("L", one.size, 255)
	diff = ImageChops.difference(one, other)
	r, g, b = diff.split()
	mask = ImageChops.lighter(ImageChops.lighter(r, g), b).point(lambda v: 255 if v else 0)
	return mask.histogram()[255], mask.getbbox(), mask


def sheet(a_file, b_file, path):
	a, b = Image.open(a_file).convert("RGB"), Image.open(b_file).convert("RGB")
	mask = difference(a, b)[2].convert("RGB")
	gap = 6
	out = Image.new("RGB", (a.width + b.width + mask.width + 2 * gap, max(a.height, b.height)), (255, 0, 255))
	out.paste(a, (0, 0))
	out.paste(b, (a.width + gap, 0))
	out.paste(mask, (a.width + b.width + 2 * gap, 0))
	out.save(path)


def main():
	args = parse_args()
	out = Path(args.out)
	a = read_hashes(args.hashes_a)
	own_b = read_hashes(args.hashes_b)
	b = {f - args.skip: h for f, h in own_b.items() if f > args.skip}
	shifts = align(a, b, args.window)
	unmatched = [f for f in sorted(b) if not shifts[f][1]]
	runs = runs_of(unmatched)
	print(f"{len(b)} frames, {len(unmatched)} with no frame of A's with their hash, in {len(runs)} runs")
	samples = set()
	for first, last in runs:
		samples.update(range(first, last + 1, args.every))
		samples.update((first + (last - first) // 2, last))
	if args.all:
		samples.update(range(min(b), max(b) + 1, args.every))
	samples = sorted(f for f in samples if f in b)
	at = {f: min((n for n in (f + shifts[f][0], f + shifts[f][0] - 1, f + shifts[f][0] + 1) if n in a),
		key=lambda n: abs(n - f - shifts[f][0]), default=None) for f in samples}
	samples = [f for f in samples if at[f] is not None]

	def both(want_a, want_b):
		with ThreadPoolExecutor(2) as pool:
			one = pool.submit(capture, args.exe_a, args, want_a, a, out / "a", {min(want_a), max(want_a)})
			two = pool.submit(capture, args.exe_b, args, want_b, own_b, out / "b", set(want_b)) if want_b else None
			return one.result(), two.result() if two else {}

	def compare(n, f):
		return difference(Image.open(from_a[n]).convert("RGB"), Image.open(from_b[f + args.skip]).convert("RGB"))

	# First the frame at the same place; the windows only for what differs there, in a second run of A.
	from_a, from_b = both({at[f] for f in samples}, {f + args.skip for f in samples}) if samples else ({}, {})
	differ = [f for f in samples if compare(at[f], f)[0]]
	windows = {f: [n for n in range(f + shifts[f][0] - args.window, f + shifts[f][0] + args.window + 1) if n in a]
		for f in differ}
	if differ:
		from_a.update(both({n for w in windows.values() for n in w}, set())[0])
	left = 0
	for f in differ:
		best = None
		for n in windows[f]:
			pixels, box, _ = compare(n, f)
			key = (pixels, abs(n - f - shifts[f][0]))
			if best is None or key < best[0]:
				best = (key, n, box)
		if best[0][0] == 0:
			continue
		left += 1
		(pixels, _), n, box = best
		name = out / f"diff_{f:05d}_a{n:05d}.png"
		sheet(from_a[n], from_b[f + args.skip], name)
		run = next((r for r in runs if r[0] <= f <= r[1]), [f, f])
		print(f"B {f} (run {run[0]}-{run[1]}): nearest A {n}, {pixels} pixels differ in {box} -> {name.name}")
	print(f"{len(samples)} frames captured, {left} still differ")
	return 1 if left else 0


if __name__ == "__main__":
	sys.exit(main())
