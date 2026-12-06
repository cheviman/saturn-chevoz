#!/usr/bin/env python3
#
#    Name:         window_backup.py
#    Description:  #264's measure of chevoz's backup memory files: a game that saves by itself writes its file in the
#                  data folder, and a second run (a restart) loads it, so the game finds its save and the file comes
#                  back the same. The control: a run with no data folder writes nothing.
#    Version:      0.1.0
#    Created:      29-11-2026
#    Modified:     29-11-2026
#    Author:       Sebastian Toyos
#
#    py emu/tests/compare/window_backup.py <chevoz> <bios> <roms dir> <work dir> [--frames N]
#
# Daytona USA saves DAYTONA__00 to the internal memory by itself within 3000 frames with BIOS 1.00a (U)
# (backup_images.py, #150). The file is <data>/backup/<product>.internal.bkr.

import os
import shutil
import subprocess
import sys

DISC = "Daytona USA (USA)/Daytona USA (USA).cue"
SAVE_NAME = b"DAYTONA__00"
INTERNAL_SIZE = 0x10000   # the 64 Kbyte region at 0x00180000 (SCU User's Manual, third version, Figure 1.3, p. 4)


def run(chevoz, bios, disc, frames, work, tag, data):
	cmd = [chevoz, "--bios", bios, "--disc", disc, "--frames", str(frames), "--frame-hashes", os.path.join(work, tag + ".txt")]
	if data:
		cmd += ["--data", data]
	with open(os.path.join(work, tag + ".log"), "w", encoding="utf-8", errors="replace") as log:
		return subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT).returncode


def main(argv):
	if len(argv) < 5:
		sys.stderr.write("usage: py window_backup.py <chevoz> <bios> <roms dir> <work dir> [--frames N]\n")
		return 2
	chevoz, bios, roms, work = (os.path.abspath(a) for a in argv[1:5])
	frames = int(argv[argv.index("--frames") + 1]) if "--frames" in argv else 3000
	disc = os.path.join(roms, DISC)
	shutil.rmtree(work, ignore_errors=True)
	data = os.path.join(work, "data")
	os.makedirs(data)
	failed = 0

	def check(ok, what):
		nonlocal failed
		print(("ok " if ok else "FAIL ") + what, flush=True)
		if not ok:
			failed += 1

	check(run(chevoz, bios, disc, frames, work, "control", None) == 0, "the control run (no --data) ran")
	check(not os.path.exists(os.path.join(work, "backup")), "the control wrote no backup folder")

	check(run(chevoz, bios, disc, frames, work, "first", data) == 0, "the first run ran")
	folder = os.path.join(data, "backup")
	files = sorted(os.listdir(folder)) if os.path.isdir(folder) else []
	internal = [f for f in files if f.endswith(".internal.bkr")]
	check(len(internal) == 1, "the first run wrote one internal memory file: %s" % files)
	if not internal:
		return 1
	path = os.path.join(folder, internal[0])
	first = open(path, "rb").read()
	check(len(first) == INTERNAL_SIZE, "the file is the 64 KB memory (%d bytes)" % len(first))
	# The memory is byte-wide on the odd addresses: the save's name reads from every other byte.
	check(SAVE_NAME in first[1::2] or SAVE_NAME in first, "the game's save %s is in the file" % SAVE_NAME.decode())

	shutil.copy(path, path + ".first")
	check(run(chevoz, bios, disc, frames, work, "second", data) == 0, "the second run (the restart) ran")
	second = open(path, "rb").read()
	check(second == first, "after the restart the memory is the one the first run left (the game found its save, no new one)")
	# Said, not checked: whether the game shows anything different with its save found is the game's business.
	differs = open(os.path.join(work, "first.txt")).read() != open(os.path.join(work, "second.txt")).read()
	print("note: the restart's frames %s the first run's" % ("differ from" if differs else "are the same as"))
	return 1 if failed else 0


if __name__ == "__main__":
	sys.exit(main(sys.argv))
