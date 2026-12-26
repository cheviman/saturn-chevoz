#!/usr/bin/env python3
"""A run with a per-game cartridge (#91), the window's program without a window: chevoz --frames with --data, whose
settings.ini has a global cartridge and another for one game. The boot ROM shows the cartridge's ID byte (CS1's last,
24FFFFFFH) as the back screen's color, so the frames say which cartridge was in the slot: the game with its own
setting runs as with that cartridge set globally, another game as with the global one, and the two differ.
  game_cart.py <chevoz> <work folder>"""
import pathlib
import shutil
import struct
import subprocess
import sys

FRAMES = 5
SECTOR = 2048


def boot_rom():
	rom = bytearray(0x80000)
	struct.pack_into(">II", rom, 0, 0x100, 0x06100000)   # the reset PC and SP (SH7604 manual, table 4.4)
	code = [
		0xD107,   # MOV.L @(7,PC),R1: the cartridge's ID
		0xD408,   # MOV.L @(8,PC),R4: TVMD
		0xD508,   # MOV.L @(8,PC),R5: VDP2 VRAM, the back screen's color after reset (ST-058-R2 ch. 7)
		0xD709,   # MOV.L @(9,PC),R7: TVMD's DISP
		0x2471,   # MOV.W R7,@R4
		0x6010,   # loop: MOV.B @R1,R0
		0x2501,   # MOV.W R0,@R5
		0xAFFC,   # BRA loop
		0x0009,   # NOP
	]
	struct.pack_into(">%dH" % len(code), rom, 0x100, *code)
	# Each MOV.L's long: (its address + 4, the low two bits clear) + disp * 4.
	for at, disp, value in ((0x100, 7, 0x24FFFFFF), (0x102, 8, 0x25F80000), (0x104, 8, 0x25E00000), (0x106, 9, 0x8000)):
		struct.pack_into(">I", rom, ((at + 4) & ~3) + disp * 4, value)
	return bytes(rom)


def disc(product):
	image = bytearray(24 * SECTOR)
	for at, text, width in ((0x00, "SEGA SEGASATURN", 16), (0x10, "SEGA TP T-000", 16), (0x20, product, 10),
			(0x2A, "V1.001", 6), (0x30, "19961122", 8), (0x38, "CD-1/1", 8), (0x40, "JUE", 16), (0x60, "TEST", 112)):
		image[at:at + width] = text.ljust(width).encode()
	return bytes(image)


def main():
	chevoz, work = sys.argv[1], pathlib.Path(sys.argv[2]).resolve()
	shutil.rmtree(work, ignore_errors=True)
	work.mkdir(parents=True)
	(work / "bios.bin").write_bytes(boot_rom())
	(work / "own.iso").write_bytes(disc("T-0001G"))
	(work / "other.iso").write_bytes(disc("T-0002G"))

	def run(name, settings, game):
		data = work / name
		data.mkdir()
		(data / "settings.ini").write_text(settings)
		out = work / (name + ".hashes")
		done = subprocess.run([chevoz, "--bios", str(work / "bios.bin"), "--data", str(data), "--frames", str(FRAMES),
			"--disc", str(work / game), "--frame-hashes", str(out)], capture_output=True, text=True)
		if done.returncode != 0:
			sys.exit(f"FAIL {name}: chevoz exit {done.returncode}\n{done.stdout}{done.stderr}")
		return out.read_text()

	both = "[global]\ncart = ram-4m\n[game T-0001G]\ncart = ram-1m\n"
	own = run("own", both, "own.iso")
	other = run("other", both, "other.iso")
	as_1m = run("as-1m", "[global]\ncart = ram-1m\n", "own.iso")
	as_4m = run("as-4m", "[global]\ncart = ram-4m\n", "own.iso")
	if as_1m == as_4m:
		sys.exit("FAIL control: the two cartridges give the same frames\n" + as_1m)
	if own != as_1m:
		sys.exit(f"FAIL the game with its own cartridge doesn't run with it:\n{own}expected\n{as_1m}")
	if other != as_4m:
		sys.exit(f"FAIL another game doesn't run with the global cartridge:\n{other}expected\n{as_4m}")
	print(f"a per-game cartridge: that game runs with it, another with the global one ({FRAMES} frames each)")


if __name__ == "__main__":
	main()
