"""
Name:         sci_common.py
Description:  What chevoz's SCI tests share (#348): the boot ROM of sci/program.c built, a headless run of it, and
              --sci-out's lines read.
Version:      0.1.0
Created:      26-12-2026
Modified:     26-12-2026
Author:       Sebastian Toyos
"""

import subprocess
from pathlib import Path

SOURCES = Path(__file__).resolve().parent / "sci"
# 9600 bit/s: 128 x (22 + 1) cycles a bit (SH7604 hardware manual 13.2.8), ten bits a character.
BIT = 128 * 23
CHARACTER = 10 * BIT
failures = []


def check(ok, name, why=""):
	print(("ok " if ok else "FAIL ") + name + ("" if ok else ": " + str(why)), flush=True)
	if not ok:
		failures.append(name)


def build(gcc, objcopy, work, name, *defines):
	work.mkdir(parents=True, exist_ok=True)
	elf, rom = work / (name + ".elf"), work / (name + ".bin")
	subprocess.run([gcc, "-m2", "-mb", "-Os", "-ffreestanding", "-fno-tree-loop-distribute-patterns", "-nostdlib",
		"-Wall", "-Wl,--no-warn-rwx-segments", "-T", str(SOURCES / "program.ld")] + ["-D" + d for d in defines]
		+ [str(SOURCES / "program.c"), "-lgcc", "-o", str(elf)], check=True)
	subprocess.run([objcopy, "-O", "binary", str(elf), str(rom)], check=True)
	return rom


def empty_disc(work):
	"""The headless takes a game: a folder with a cue of one empty data track, which the program never reads."""
	folder = work / "disc"
	folder.mkdir(parents=True, exist_ok=True)
	(folder / "disc.iso").write_bytes(bytes(2048 * 200))
	(folder / "disc.cue").write_text('FILE "disc.iso" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n', encoding="ascii")
	return folder / "disc.cue"


def command(headless, disc, rom, frames, *options):
	return [str(headless), str(disc), str(frames), str(rom)] + [str(o) for o in options]


def run(headless, disc, rom, frames, *options):
	r = subprocess.run(command(headless, disc, rom, frames, *options), capture_output=True, text=True,
		encoding="utf-8", errors="replace", timeout=300)
	if r.returncode != 0:
		raise RuntimeError("the headless ended with %d:\n%s" % (r.returncode, r.stderr[-3000:]))
	return r


def sci_out(path):
	"""--sci-out's lines as {cpu: [(frame, cycle, byte)]}."""
	lines = {"master": [], "slave": []}
	for text in Path(path).read_text().splitlines():
		frame, cpu, cycle, byte = text.split()
		lines[cpu].append((int(frame), int(cycle), int(byte, 16)))
	return lines


def text_of(lines):
	return bytes(b for _, _, b in lines)
