#!/usr/bin/env python3
"""
Name:         backup_keep.py
Description:  chevoz_headless --backup-keep (#358): a boot ROM written here adds one to a byte of the internal backup
              memory and one of the cartridge's, and shows what it found as the back screen's color, so its frames say
              what the memories held. With the option two runs from the same images give the same frame hashes and
              leave the files' bytes; without it (the control) the images are written and stderr says they changed, and
              the next run's frames differ. The same for --cart-flash with flash_image.py's program.
Version:      0.1.0
Created:      27-12-2026
Modified:     27-12-2026
Author:       Sebastian Toyos

Usage: backup_keep.py <chevoz_headless> <work folder>
"""

import os
import shutil
import struct
import subprocess
import sys

# mcp.py's assembler and disc folder and flash_image.py's program, not written twice.
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "debug"))
sys.path.insert(0, HERE)
import flash_image  # noqa: E402
import mcp  # noqa: E402

FRAMES = 4
# The backup memories' odd bytes, cache-through: the internal one at 00180000H, a backup cartridge's at 04000000H
# (SCU User's Manual, Figure 1.3); far enough in to be past the format's header.
INTERNAL = 0x20181001
CARTRIDGE = 0x24001001
TVMD = 0x25F80000
BACK_COLOR = 0x25E00000              # VDP2 VRAM: the back screen's color after reset (ST-058-R2 ch. 7)

failures = []


def check(ok, what, detail=""):
	print(("ok   " if ok else "FAIL ") + what + ("" if ok or not detail else ": " + detail))
	if not ok:
		failures.append(what)


def save_rom():
	"""Each memory's byte read, the two put into one color (the internal one's in red, the cartridge's in green), each
	written back plus one, the display on, then a branch to itself."""
	code = [("lit", 1, INTERNAL), ("lit", 2, CARTRIDGE), ("lit", 4, TVMD), ("lit", 5, BACK_COLOR), ("lit", 7, 0x8000),
		0x6010,          # MOV.B @R1,R0
		0x630C,          # EXTU.B R0,R3
		0x7001,          # ADD #1,R0
		0x2100,          # MOV.B R0,@R1
		0x6020,          # MOV.B @R2,R0
		0x660C,          # EXTU.B R0,R6
		0x7001,          # ADD #1,R0
		0x2200,          # MOV.B R0,@R2
		0x4608, 0x4608, 0x4600,   # SHLL2 R6 twice, SHLL R6: times 32, the green bits
		0x336C,          # ADD R6,R3
		0x2531,          # MOV.W R3,@R5
		0x2471,          # MOV.W R7,@R4
		0xAFFE, 0x0009]  # BRA itself; NOP
	rom = bytearray(mcp.ROM_BYTES)
	struct.pack_into(">II", rom, 0, mcp.CODE_AT, mcp.RESET_SP)
	body = mcp.assemble(mcp.CODE_AT, code)
	rom[mcp.CODE_AT:mcp.CODE_AT + len(body)] = body
	return bytes(rom)


def read(path):
	if not os.path.exists(path):
		return b""
	with open(path, "rb") as f:
		return f.read()


def main():
	if len(sys.argv) != 3:
		print("usage: backup_keep.py <chevoz_headless> <work folder>")
		return 2
	binary, work = (os.path.abspath(p) for p in sys.argv[1:3])
	shutil.rmtree(work, ignore_errors=True)
	os.makedirs(work)
	disc = os.path.join(work, "game.cd")
	mcp.disc_folder(disc)
	internal, cartridge, flash = (os.path.join(work, n) for n in ("internal.bkr", "cart.bkr", "flash.bin"))
	for name, rom in (("save-rom.bin", save_rom()), ("flash-rom.bin", flash_image.flash_rom())):
		with open(os.path.join(work, name), "wb") as f:
			f.write(rom)

	def run(name, rom, *options):
		hashes = os.path.join(work, name + ".hashes")
		made = subprocess.run([binary, disc, str(FRAMES), os.path.join(work, rom), "--frame-hashes", hashes,
			*options], capture_output=True, text=True, errors="replace")
		check(made.returncode == 0, name + " runs", made.stderr[-300:])
		return made.stderr, read(hashes)

	saves = ("--cart", "backup-4m", "--backup", internal, "--cart-backup", cartridge)
	said, _ = run("first", "save-rom.bin", *saves)
	check("changed" not in said, "images that weren't there are written with no word of a change")
	start = read(internal), read(cartridge)
	check(all(start), "both images are written")

	said, kept = run("kept", "save-rom.bin", *saves, "--backup-keep")
	_, again = run("kept-again", "save-rom.bin", *saves, "--backup-keep")
	check(bool(kept) and kept == again, "with --backup-keep, two runs from the same images give the same frames")
	check((read(internal), read(cartridge)) == start, "and leave the files' bytes")
	check("changed" not in said and "kept" in said, "and say they are kept", said[-600:])

	said, written = run("written", "save-rom.bin", *saves)
	check(written == kept, "without it, the same frames from the same images")
	check(read(internal) != start[0] and read(cartridge) != start[1], "and both images written")
	for option, image in (("--backup", internal), ("--cart-backup", cartridge)):
		check("HEADLESS: %s: the image was written and changed: %s" % (option, image) in said,
			"stderr says %s changed its image" % option, said[-600:])
	_, after = run("after", "save-rom.bin", *saves)
	check(after != kept, "control: the next run starts from another memory and its frames differ")

	# The Action Replay's flash: no image yet and kept, none is made; an erased image kept, then written.
	_, _ = run("flash-none", "flash-rom.bin", "--cart", "ar", "--cart-flash", flash, "--backup-keep")
	check(not os.path.exists(flash), "with --backup-keep a missing flash image isn't made")
	erased = bytes([0xFF]) * flash_image.FLASH_IMAGE_BYTES
	with open(flash, "wb") as f:
		f.write(erased)
	run("flash-kept", "flash-rom.bin", "--cart", "ar", "--cart-flash", flash, "--backup-keep")
	check(read(flash) == erased, "with --backup-keep the programmed flash isn't written")
	said, _ = run("flash-written", "flash-rom.bin", "--cart", "ar", "--cart-flash", flash)
	check(read(flash) != erased and "HEADLESS: --cart-flash: the image was written and changed: " + flash in said,
		"without it, it is, and stderr says so", said[-600:])

	if failures:
		print("%d failed" % len(failures))
		return 1
	print("all passed")
	return 0


if __name__ == "__main__":
	sys.exit(main())
