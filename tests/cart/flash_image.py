#!/usr/bin/env python3
"""
Name:         flash_image.py
Description:  chevoz_headless --cart-flash (#316): a boot ROM written here reads the Action Replay's flash into VDP1
              VRAM, then programs one 128-byte sector of each chip. The image is written with the sector in it, the
              even byte chip 0; a second run loads it and reads the sector back; the control, a run without the option,
              reads 0xFF. A run that leaves the flash as it found it writes no image, and an image of another size and a
              slot with no flash are refused. The data is generated here: no cartridge's dump. The program is the
              AT29C010A's (Atmel 0394F-FLASH-02/03, p. 2: a sector's bytes loaded one after another, then the cycle)
              with software data protection off, as a new chip.
Version:      0.1.0
Created:      26-12-2026
Modified:     26-12-2026
Author:       Sebastian Toyos

Usage: flash_image.py <chevoz_headless> <work folder>
"""

import os
import shutil
import struct
import subprocess
import sys

# mcp.py's assembler and disc folder, not written twice.
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "debug"))
import mcp  # noqa: E402

FRAMES = 3                           # past the load period (150 us) and the write cycle (10 ms)
FLASH = 0x22000000                   # MacDonald's notes: the flash, cache-through
VDP1_VRAM = 0x25C00000               # SCU User's Manual, Figure 1.3, p. 4
FLASH_IMAGE_BYTES = 0x40000          # two chips of 128 Kbyte
SECTOR_AT = 0x1000                   # a bus offset at a sector's start in both chips: chip address 0x800
BUS_SECTOR_BYTES = 256               # 128 bytes of each chip
# Bytes no erased or zeroed memory holds in this order, and the two chips' differ: the lane swapped is seen.
PATTERN = bytes((i * 7 + 3) & 0xFF for i in range(BUS_SECTOR_BYTES))
ERASED = bytes([0xFF]) * BUS_SECTOR_BYTES

failures = []


def check(ok, what, detail=""):
	print(("ok   " if ok else "FAIL ") + what + ("" if ok or not detail else ": " + detail))
	if not ok:
		failures.append(what)


def flash_rom():
	"""The sector read into VDP1 VRAM word by word, then PATTERN's words loaded into it (MOV.W: a word to each chip's
	load period, well inside tBLC), then a branch to itself."""
	words = BUS_SECTOR_BYTES // 2
	code = [("lit", 1, FLASH + SECTOR_AT), ("lit", 2, VDP1_VRAM), ("lit", 3, words),
		("label", "read"),
		0x6015,                          # MOV.W @R1+,R0
		mcp.MOVL(0, 2) - 1,              # MOV.W R0,@R2
		0x7202, 0x4310, ("bf", "read"),  # ADD #2,R2; DT R3; BF read
		("lit", 1, FLASH + SECTOR_AT), ("lit", 2, mcp.CODE_AT + 0x400), ("lit", 3, words),
		("label", "load"),
		0x6025,                          # MOV.W @R2+,R0
		mcp.MOVL(0, 1) - 1,              # MOV.W R0,@R1
		0x7102, 0x4310, ("bf", "load"),  # ADD #2,R1; DT R3; BF load
		0xAFFE, 0x0009]                  # BRA itself; NOP
	rom = bytearray(mcp.ROM_BYTES)
	struct.pack_into(">II", rom, 0, mcp.CODE_AT, mcp.RESET_SP)
	body = mcp.assemble(mcp.CODE_AT, code)
	rom[mcp.CODE_AT:mcp.CODE_AT + len(body)] = body
	rom[mcp.CODE_AT + 0x400:mcp.CODE_AT + 0x400 + len(PATTERN)] = PATTERN
	return bytes(rom)


def main():
	if len(sys.argv) != 3:
		print("usage: flash_image.py <chevoz_headless> <work folder>")
		return 2
	binary, work = (os.path.abspath(p) for p in sys.argv[1:3])
	shutil.rmtree(work, ignore_errors=True)
	os.makedirs(work)
	bios = os.path.join(work, "flash-rom.bin")
	with open(bios, "wb") as f:
		f.write(flash_rom())
	disc = os.path.join(work, "game.cd")
	mcp.disc_folder(disc)
	image = os.path.join(work, "flash.bin")

	def run(name, *options, cart="ar"):
		dump = os.path.join(work, name)
		made = subprocess.run([binary, disc, str(FRAMES), bios, "--cart", cart, "--dump", dump] + list(options),
			capture_output=True, text=True, errors="replace")
		read = b""
		if made.returncode == 0:
			with open(os.path.join(dump, "vdp1-vram.bin"), "rb") as f:
				read = f.read(BUS_SECTOR_BYTES)
		return made, read

	def contents():
		if not os.path.exists(image):
			return b""
		with open(image, "rb") as f:
			return f.read()

	made, read = run("first", "--cart-flash", image)
	check(made.returncode == 0 and read == ERASED, "no image yet: the sector reads erased", made.stderr[-300:])
	written = contents()
	expected = bytearray([0xFF]) * FLASH_IMAGE_BYTES
	expected[SECTOR_AT:SECTOR_AT + BUS_SECTOR_BYTES] = PATTERN
	check(written == bytes(expected), "the image holds the programmed sector, the even byte chip 0",
		"%d bytes, sector %s" % (len(written), written[SECTOR_AT:SECTOR_AT + 8].hex()))

	before = os.stat(image).st_mtime_ns if written else 0
	made, read = run("second", "--cart-flash", image)
	check(made.returncode == 0 and read == PATTERN, "a new machine loads the image and reads the sector back",
		"read %s, %s" % (read[:8].hex(), made.stderr[-300:]))
	check(bool(written) and os.stat(image).st_mtime_ns == before and contents() == written
		and "flash written" not in made.stderr, "the same bytes programmed again: the image is not written")

	made, read = run("control")
	check(made.returncode == 0 and read == ERASED, "control: without --cart-flash the sector reads 0xFF",
		"read %s, %s" % (read[:8].hex(), made.stderr[-300:]))

	with open(image, "wb") as f:
		f.write(bytes(FLASH_IMAGE_BYTES // 2))
	made, _ = run("short", "--cart-flash", image)
	check(made.returncode == 2 and "--cart-flash" in made.stderr and contents() == bytes(FLASH_IMAGE_BYTES // 2),
		"an image of another size is refused and left as it was", "exit %d" % made.returncode)
	made, _ = run("noflash", "--cart-flash", image, cart="ram-4m")
	check(made.returncode == 2 and "no cartridge with flash" in made.stderr, "a slot with no flash is refused",
		"exit %d" % made.returncode)

	if failures:
		print("%d failed" % len(failures))
		return 1
	print("all passed")
	return 0


if __name__ == "__main__":
	sys.exit(main())
