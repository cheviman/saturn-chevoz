#!/usr/bin/env python3
# Name:        host_names.py
# Description: chevoz_headless with every file it takes under a folder named with letters no one code page writes
#              (#356): the disc, the BIOS, the input file, and each file it writes and reads back. Each must be where
#              it was named, and nothing else may appear beside that folder.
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
AT = 4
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
	headless, work = sys.argv[1], pathlib.Path(sys.argv[2]).resolve()
	shutil.rmtree(work, ignore_errors=True)
	root = work / NAMES
	root.mkdir(parents=True)
	(root / "bios.bin").write_bytes(boot_rom())
	(root / "game.iso").write_bytes(disc())
	(root / "input.json").write_text('[{"frame":1,"set":{"pad1a":127}}]')
	(root / "sci-in.txt").write_text("2 master 100 41\n")

	def run(*more):
		done = subprocess.run([headless, str(root / "game.iso"), str(FRAMES), str(root / "bios.bin"), *more],
			capture_output=True, cwd=work.parent)
		said = (done.stdout + done.stderr).decode("utf-8", errors="replace")
		if done.returncode != 0:
			sys.exit(f"FAIL chevoz_headless exit {done.returncode} with {ascii(more)}\n{ascii(said[-800:])}")
		return said

	def written(*names):
		missing = [name for name in names if not (root / name).is_file() or not (root / name).stat().st_size]
		if missing:
			sys.exit(f"FAIL not written under the folder: {missing}")

	def at(name):
		return str(root / name)

	said = run("--input", at("input.json"), "--png", at("shot.png"), "--frame-hashes", at("run.hashes"),
		"--audio", at("sound.wav"), "--dump", at("dump"), "--backup", at("internal.bkr"), "--cart", "backup-4m",
		"--cart-backup", at("cart.bkr"), "--smem-file", at("smem.bin"), "--save-state", f"{AT}:{at('saved.state')}",
		"--zones", at("zones.txt"), "--counts", at("counts.txt"), "--profile", f"{AT}:{at('profile.txt')}",
		"--vdp2-reads", at("reads.txt"), "--scsp-keys", at("keys.txt"), "--mednafen-debug", at("mednafen.txt"),
		"--scu-dsp-trace", at("dsp.txt"), "--sci-out", at("sci-out.txt"), "--power-on-first", f"{at('game.iso')}:2",
		"--drive-disc", at("game.iso"), "--cart", "backup-4m", "--cart-backup", at("cart.bkr"))
	written("shot.png", "run.hashes", "sound.wav", "dump/vdp2-vram.bin", "internal.bkr", "cart.bkr", "smem.bin",
		"saved.state", "counts.txt", "profile.txt")
	absent = [name for name in ("zones.txt", "reads.txt", "keys.txt", "mednafen.txt", "dsp.txt", "sci-out.txt")
		if not (root / name).is_file()]
	if absent:
		sys.exit(f"FAIL not opened under the folder: {absent}")
	if at("game.iso") not in said:
		sys.exit("FAIL the paths it says aren't the ones given, in UTF-8:\n" + ascii(said[:600]))

	# Read back: the state, the memories, a recording and the serial input.
	run("--load-state", at("saved.state"), "--sci-in", at("sci-in.txt"), "--frame-hashes", at("loaded.hashes"),
		"--backup", at("internal.bkr"), "--smem-file", at("smem.bin"), "--drive-disc", at("game.iso"), "--cart", "backup-4m", "--cart-backup", at("cart.bkr"))
	run("--record", at("run.rec"), "--frame-hashes", at("recorded.hashes"), "--input", at("input.json"))
	run("--replay", at("run.rec"), "--frame-hashes", at("replayed.hashes"))
	written("loaded.hashes", "run.rec", "replayed.hashes")
	if (root / "replayed.hashes").read_bytes() != (root / "recorded.hashes").read_bytes():
		sys.exit("FAIL the replay gives other frames than the run it recorded")
	beside = [p.name for p in work.iterdir()]
	if beside != [NAMES]:
		sys.exit(f"FAIL made beside the folder: {ascii(beside)}")
	print("host names: chevoz_headless reads and writes under that folder")


if __name__ == "__main__":
	main()
