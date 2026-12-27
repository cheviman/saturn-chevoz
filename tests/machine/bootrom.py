#!/usr/bin/env python3
"""
Name:         bootrom.py
Description:  chevoz's own boot ROM (#335, firmware/bootrom) with no console BIOS: a disc made here, its IP.BIN only a
              header and its first file behind a folder, boots on the ROM and its program (bootrom_program.c) calls the
              services, takes SCU interrupts (nesting and registers) and reads its own 450 KB back. Controls: the same
              disc without the header, and one whose root holds no file, stop with the reason on the SCI. The log must
              say the ROM is not the console's.
Version:      0.1.0
Created:      26-12-2026
Modified:     26-12-2026
Author:       Sebastian Toyos

Usage: bootrom.py <chevoz_headless> <chevoz-bootrom.bin> <sh2eb-elf-gcc> <sh2eb-elf-objcopy> <work folder>
"""

import struct
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROM_SOURCES = HERE.parent.parent / "firmware" / "bootrom"
SECTOR = 2048
PROGRAM_AT = 0x06004000
PATTERN_AT = 0x06010000
PATTERN_WORDS = 450 * 1024 // 4
PATTERN_STEP = 0x9E3779B1
FRAMES = 3000
LINKER = """OUTPUT_FORMAT("elf32-sh")
ENTRY(_main)
SECTIONS { . = 0x06004000; .text : { *(.text.startup .text.startup.*) *(.text .text.*) *(.rodata .rodata.*) }
	.data : { *(.data .data.*) *(.bss .bss.* COMMON) } /DISCARD/ : { *(.comment) *(.eh_frame) } }
"""
CHECKS = ["start", "file", "IP.BIN at 06002000", "clock mode and mask at start", "V-blank-in handler", "scu get",
	"cpu set on the slave's table", "slave at its entry, interrupts masked", "clock change",
	"V-blank-in after the clock change", "priorities of table 2.1", "registers kept over a handler",
	"a higher level comes in over a long handler", "a replaced table holds it back", "and lets it in again after",
	"a handler's own mask change stays"]


def compile_program(gcc, objcopy, work, source):
	"""A program of this folder linked at PROGRAM_AT, its main first (.text.startup): the bytes."""
	(work / "program.ld").write_text(LINKER, encoding="ascii")
	elf, binary = work / "program.elf", work / "program.bin"
	subprocess.run([gcc, "-m2", "-mb", "-Os", "-ffreestanding", "-nostdlib", "-fno-tree-loop-distribute-patterns",
		"-Wall", "-I", str(ROM_SOURCES), "-T", str(work / "program.ld"), str(HERE / source), "-lgcc", "-o", str(elf)],
		check=True)
	subprocess.run([objcopy, "-O", "binary", str(elf), str(binary)], check=True)
	return binary.read_bytes()


def program(gcc, objcopy, work):
	"""The first file: the program and the pattern at PATTERN_AT."""
	code = compile_program(gcc, objcopy, work, "bootrom_program.c")
	assert len(code) <= PATTERN_AT - PROGRAM_AT
	words = b"".join(struct.pack(">I", i * PATTERN_STEP & 0xFFFFFFFF) for i in range(PATTERN_WORDS))
	return code.ljust(PATTERN_AT - PROGRAM_AT, b"\0") + words


def both(value, fmt):
	return struct.pack("<" + fmt, value) + struct.pack(">" + fmt, value)


def record(name, extent, size, flags):
	"""A directory record (ECMA-119 9.1), dated 1996-01-01."""
	length = 33 + len(name) + (1 - len(name) % 2)
	return (bytes([length, 0]) + both(extent, "I") + both(size, "I") + bytes([96, 1, 1, 0, 0, 0, 0, flags, 0, 0]) +
		both(1, "H") + bytes([len(name)]) + name).ljust(length, b"\0")


def disc(folder, name, header, file):
	"""A .cue and its 2048-byte .iso: IP.BIN's header at sector 0, the volume descriptor at 16, the root at 18 with a
	folder AAA before the file, when there is one."""
	root_at, sub_at, file_at = 18, 19, 20
	sectors = file_at + (len(file or b"") + SECTOR - 1) // SECTOR + 150
	image = bytearray(sectors * SECTOR)

	def put(sector, data):
		image[sector * SECTOR:sector * SECTOR + len(data)] = data

	ip = bytearray(256)
	ip[:16] = header
	ip[0x10:0x20] = b"SEGA TP KAISHA-A"
	ip[0x20:0x40] = b"T-000000  V1.00019960101CD-1/1  "
	ip[0x40:0x50] = b"JTUBKAEL        "[:16]
	ip[0x50:0x60] = b"J               "
	struct.pack_into(">I", ip, 0xF0, PROGRAM_AT)
	put(0, ip)
	root = record(b"\0", root_at, SECTOR, 2) + record(b"\1", root_at, SECTOR, 2) + record(b"AAA", sub_at, SECTOR, 2)
	if file is not None:
		root += record(b"B.BIN;1", file_at, len(file), 0)
		put(file_at, file)
	put(root_at, root)
	put(sub_at, record(b"\0", sub_at, SECTOR, 2) + record(b"\1", root_at, SECTOR, 2))
	pvd = bytearray(SECTOR)
	pvd[:8] = b"\1CD001\1\0"
	pvd[80:88] = both(sectors, "I")
	pvd[120:124] = both(1, "H")
	pvd[124:128] = both(1, "H")
	pvd[128:132] = both(SECTOR, "H")
	pvd[156:190] = record(b"\0", root_at, SECTOR, 2)
	put(16, pvd)
	put(17, b"\xffCD001\1")
	(folder / f"{name}.iso").write_bytes(image)
	cue = folder / f"{name}.cue"
	cue.write_text(f'FILE "{name}.iso" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n', encoding="ascii")
	return cue


def boot(headless, rom, cue, last, extra=()):
	"""The run's SCI text and log: to the SCI's line `last`, or FRAMES frames; `extra`: more options."""
	sci = cue.with_suffix(".sci")
	sci.unlink(missing_ok=True)
	r = subprocess.run([headless, str(cue), str(FRAMES), rom, "--sci-out", str(sci), "--sci-until", last, *extra],
		capture_output=True, text=True, errors="replace")
	# --sci-out has a line a character: the frame, the SH-2, its cycle and the byte in hex.
	rows = sci.read_text(encoding="ascii").split("\n") if sci.is_file() else []
	text = "".join(chr(int(row.split()[3], 16)) for row in rows if row.split()[1:2] == ["master"])
	return text, r.stdout + r.stderr


def main():
	headless, rom, gcc, objcopy, work = sys.argv[1:]
	work = Path(work)
	work.mkdir(parents=True, exist_ok=True)
	bad = 0

	def report(ok, what):
		nonlocal bad
		bad += not ok
		print(("ok   " if ok else "FAIL ") + what)

	code = program(gcc, objcopy, work)
	good = b"SEGA SEGASATURN "
	text, log = boot(headless, rom, disc(work, "program", good, code), "DONE")
	for check in CHECKS:
		report(f"ok {check}\n" in text, check)
	report(text.endswith("DONE\n") and "FAIL" not in text, "the program ran to its end")
	report("not the console's BIOS" in log, "the log says the ROM isn't the console's")
	for name, header, file, why in (
			("no-header", b"SEGA SEGAMEGACD ", code, "the disc has no IP.BIN header"),
			("no-file", good, None, "no first file in the disc's root directory")):
		line = f"chevoz bootrom: {why}"
		text, log = boot(headless, rom, disc(work, name, header, file), line)
		report(text == line + "\n", f"control, {name}: {text.strip()!r}")
	if bad:
		print(log[-2000:])
	return 1 if bad else 0


if __name__ == "__main__":
	sys.exit(main())
