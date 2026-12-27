#!/usr/bin/env python3
# Name:        host_names.py
# Description: The window's program without a window (--frames) on a data folder, BIOS and disc under a folder named
#              with letters no one code page writes (#356): its hashes, end states, save state and recording are
#              written under that folder and read back, and nothing else appears beside it. The paths of main.cpp's
#              own, which test_app_host_names can't reach.
# Version:     0.1.0
# Created:     27-12-2026
# Modified:    27-12-2026
# Author:      Sebastian Toyos
import pathlib
import shutil
import struct
import subprocess
import sys

FRAMES = 8
SAVE_AT = 4
SECTOR = 2048
NAMES = "\u30bb\u30fc\u30d6 \u00f1 \u6e2c\u8a66"   # Japanese, an n with a tilde, Chinese


def boot_rom():
	rom = bytearray(0x80000)
	struct.pack_into(">II", rom, 0, 0x100, 0x06100000)   # PC and SP (SH7604 manual, table 4.4)
	struct.pack_into(">HH", rom, 0x100, 0xAFFE, 0x0009)  # BRA on itself and its delay slot
	return bytes(rom)


def disc():
	image = bytearray(24 * SECTOR)
	for at, text, width in ((0x00, "SEGA SEGASATURN", 16), (0x10, "SEGA TP T-000", 16), (0x20, "T-0001G", 10),
			(0x2A, "V1.001", 6), (0x30, "19961122", 8), (0x38, "CD-1/1", 8), (0x40, "JUE", 16), (0x60, "TEST", 112)):
		image[at:at + width] = text.ljust(width).encode()
	return bytes(image)


def main():
	chevoz, work = sys.argv[1], pathlib.Path(sys.argv[2]).resolve()
	shutil.rmtree(work, ignore_errors=True)
	root = work / NAMES
	data = root / "data"
	data.mkdir(parents=True)
	(root / "bios.bin").write_bytes(boot_rom())
	(root / "game.iso").write_bytes(disc())

	def run(*more):
		done = subprocess.run([chevoz, "--bios", str(root / "bios.bin"), "--data", str(data), "--frames", str(FRAMES),
			"--disc", str(root / "game.iso"), *more], capture_output=True)
		if done.returncode != 0:
			sys.exit(f"FAIL chevoz exit {done.returncode} with {ascii(more)}\n{done.stderr.decode(errors='replace')!a}")

	def written(*names):
		missing = [name for name in names if not (root / name).is_file() or not (root / name).stat().st_size]
		if missing:
			sys.exit(f"FAIL not written under the folder: {missing}")

	run("--frame-hashes", str(root / "run.hashes"), "--end-state", str(root / "run.end"),
		"--record", str(root / "run.rec"), "--save-state", f"{SAVE_AT}:{root / 'saved.state'}")
	written("run.hashes", "run.end", "run.rec", "saved.state")
	run("--frame-hashes", str(root / "replay.hashes"), "--replay", str(root / "run.rec"))
	written("replay.hashes")
	if (root / "replay.hashes").read_bytes() != (root / "run.hashes").read_bytes():
		sys.exit("FAIL the replay gives other frames than the run it recorded")
	run("--frame-hashes", str(root / "loaded.hashes"), "--load-state", str(root / "saved.state"))
	written("loaded.hashes")
	beside = [p.name for p in work.iterdir()]
	if beside != [NAMES]:
		sys.exit(f"FAIL made beside the folder: {ascii(beside)}")
	print("host names: the window's program reads and writes under that folder")


if __name__ == "__main__":
	main()
