#!/usr/bin/env python3
"""
Name:         not_a_disc.py
Description:  A path that is neither a disc nor a folder (#233): chevoz_headless exits with the reason on stderr
              instead of mounting the first .cue beside it, as `--disc hello.elf` did. Refused: an ELF and a text
              file beside a real disc, and a name with nothing there (a folder's name mistyped mounted its parent's
              first .cue). Controls: the same disc mounts as its .cue, its .iso, its folder and the disc folder it
              was mastered from, so a refusal is the path's, not a broken disc or headless. The disc is satdisc's
              iso and cue (as the SDK masters one) of mcp.py's disc folder; the BIOS is mcp.py's boot ROM, which
              never reads the disc.
Version:      0.1.1
Created:      10-12-2026
Modified:     29-12-2026 (0.1.1: satdisc cue's arguments since cheviman/saturn-fullset#1116)
Author:       Sebastian Toyos

Usage: not_a_disc.py <chevoz_headless> <satdisc> <work folder>
"""

import os
import shutil
import subprocess
import sys

# mcp.py's synthetic BIOS and disc folder, not written twice.
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "debug"))
import mcp  # noqa: E402

FRAMES = 1
MOUNTED = "HEADLESS: disc mounted -> "
PRODUCT = "T-TEST-MCP"            # the product number mcp.disc_folder's IP.BIN carries
ELF_MAGIC = b"\x7fELF"            # the file #233 was found with is the SDK's hello.elf
ELF_HEADER_BYTES = 52             # an ELF32 header's size: the rest of it left at 0

failures = []


def check(ok, what, detail=""):
	print(("ok   " if ok else "FAIL ") + what + ("" if ok or not detail else ": " + detail))
	if not ok:
		failures.append(what)


def headless(binary, bios, disc):
	return subprocess.run([binary, disc, str(FRAMES), bios], capture_output=True, text=True, errors="replace")


def main():
	if len(sys.argv) != 4:
		print("usage: not_a_disc.py <chevoz_headless> <satdisc> <work folder>")
		return 2
	binary, satdisc, work = (os.path.abspath(p) for p in sys.argv[1:4])
	shutil.rmtree(work, ignore_errors=True)
	os.makedirs(work)

	bios = os.path.join(work, "count-rom.bin")
	with open(bios, "wb") as f:
		f.write(mcp.boot_rom())
	source = os.path.join(work, "game.cd")
	mcp.disc_folder(source)
	disc = os.path.join(work, "disc")
	os.makedirs(disc)
	for cmd in ([satdisc, "iso", source, os.path.join(source, "IP.BIN"), disc, "game"],
			[satdisc, "cue", os.path.join(disc, "game.iso")]):   # no track named: the data track alone
		made = subprocess.run(cmd, capture_output=True, text=True, errors="replace")
		if made.returncode != 0:
			print("FAIL %s exited %d: %s" % (" ".join(cmd), made.returncode, made.stderr.strip()))
			return 1
	with open(os.path.join(disc, "hello.elf"), "wb") as f:
		f.write(ELF_MAGIC + bytes(ELF_HEADER_BYTES - len(ELF_MAGIC)))
	with open(os.path.join(disc, "notes.txt"), "w") as f:
		f.write("not a disc\n")

	for path, what in ((os.path.join(disc, "game.cue"), "its .cue"), (os.path.join(disc, "game.iso"), "its .iso"),
			(disc, "its folder"), (source, "the disc folder it was mastered from")):
		run = headless(binary, bios, path)
		check(run.returncode == 0 and MOUNTED in run.stdout and PRODUCT in run.stdout,
			"control: the disc mounts as " + what, "exit %d, stderr %r" % (run.returncode, run.stderr.strip()[-300:]))

	for path, reason in ((os.path.join(disc, "hello.elf"), "neither a disc image"),
			(os.path.join(disc, "notes.txt"), "neither a disc image"),
			(os.path.join(disc, "no-such-folder"), "no such file or folder")):
		run = headless(binary, bios, path)
		check(run.returncode != 0 and "HEADLESS: %s: %s" % (path, reason) in run.stderr and MOUNTED not in run.stdout,
			"%s is refused with the reason, nothing mounted" % os.path.basename(path),
			"exit %d, stdout %r, stderr %r" % (run.returncode, run.stdout.strip()[-200:], run.stderr.strip()[-300:]))

	if failures:
		print("%d failed" % len(failures))
		return 1
	print("not a disc: every check passed")
	return 0


if __name__ == "__main__":
	sys.exit(main())
