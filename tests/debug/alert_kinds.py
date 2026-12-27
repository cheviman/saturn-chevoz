"""
 *    Name:         alert_kinds.py
 *    Description:  Each kind of alert of docs/debug-contract.md section 5 (#92): a boot ROM written here that raises it
 *                  and, beside it, one that does what comes closest and doesn't.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
"""

import re
import struct
import subprocess
import sys
from pathlib import Path

from alerts import Asm, CODE_AT, disc

FRAMES = 8
ASLEEP = 3                              # --alert-wait-frames, for the SH-2 asleep
DATA_AT = 0x4000                        # in the ROM, what the program copies

WRAM = 0x26010000
SOUND = 0x25A00000
VDP1_VRAM, VDP1 = 0x25C00000, 0x25D00000
VDP2 = 0x25F80000
SCU = 0x25FE0000                        # SCU User's Manual 3
CD = 0x25890000
SMPC_COMREG = 0x2010001F                # ST-169-R1: SNDON is command 06H


def after_change(a):
	"""Waits for the display's lines to begin again (TVSTAT's VBLANK, ST-058-R2 2), and some lines more: what follows
	has a whole field before the next frame buffer change."""
	a.load(1, VDP2)
	a.load(0, 0x8000)
	a.write(2, 0, 1)                    # TVMD: the display on
	a.load(1, VDP2 + 4)
	for branch, label in ((0x8900, "in"), (0x8B00, "out")):
		a.label(label)
		a.read(2, 1, 0)
		a.op(0xC808)                    # TST #8,R0
		a.branch(branch, label)
	a.load(3, 3000)
	a.label("some")
	a.op(0x4310)                        # DT R3
	a.branch(0x8B00, "some")


def boot(writes=(), copies=(), tail=(), sync=False):
	"""Copies each (address, bytes) of `copies` a word at a time, then makes each (address, size, value) of `writes`,
	then `tail`'s instructions, then loops."""
	a = Asm()
	data = bytearray()
	for dest, what in copies:
		a.load(2, DATA_AT + len(data))
		a.load(1, dest)
		a.load(3, len(what) // 2)
		label = f"copy{len(data)}"
		a.label(label)
		a.op(0x6025)                    # MOV.W @R2+,R0
		a.write(2, 0, 1)
		a.op(0x7102)                    # ADD #2,R1
		a.op(0x4310)                    # DT R3
		a.branch(0x8B00, label)         # BF
		data += what
	if sync:
		after_change(a)
	for address, size, value in writes:
		a.load(1, address)
		a.load(0, value)
		a.write(size, 0, 1)
	for word in tail:
		a.op(word)
	a.label("end")
	a.branch(0xA000, "end")
	rom = bytearray(a.rom())
	assert CODE_AT + 2 * len(a.code) + 4 * len(a.literals) < DATA_AT
	rom[DATA_AT:DATA_AT + len(data)] = data
	return bytes(rom)


def words(*values):
	return struct.pack(f">{len(values)}H", *values)


def table(ctrl, link=0, pmod=0x00C0, colr=0x801F, xy=()):
	"""A VDP1 command table (ST-013-R3 3): its sixteen words."""
	xy = list(xy) + [0] * (8 - len(xy))
	return words(ctrl, link, pmod, colr, 0, 0, *[v & 0xFFFF for v in xy], 0, 0)


def polygons(count):
	"""`count` polygons over the whole 320 x 224 screen, then the draw end: each about 71,680 dots."""
	full = (0, 0, 319, 0, 319, 223, 0, 223)
	return b"".join(table(0x0004, xy=full) for _ in range(count)) + table(0x8000)


DRAW = [(VDP1 + 0x04, 2, 1)]            # PTMR 01B: draw now


def dma(source, dest, count):
	"""SCU level 0, direct, started by hand: reads add 4, writes add 2."""
	return [(SCU + 0x00, 4, source & 0x07FFFFFF), (SCU + 0x04, 4, dest & 0x07FFFFFF), (SCU + 0x08, 4, count),
		(SCU + 0x0C, 4, 0x101), (SCU + 0x14, 4, 7), (SCU + 0x10, 4, 0x101)]


def dsp(*program):
	"""The SCU DSP's program loaded at 0 and run (PPAF's LEF and EXF)."""
	return [(SCU + 0x80, 4, 0x8000)] + [(SCU + 0x84, 4, word) for word in program] + [(SCU + 0x80, 4, 0x18000)]


def sound(code):
	"""The 68000's program at 400H, its stack and vector 4 (illegal instruction) in sound RAM, then SNDON."""
	vectors = struct.pack(">II", 0x7F000, 0x400) + b"\0" * 8 + struct.pack(">I", 0x500)
	return boot(copies=[(SOUND, vectors), (SOUND + 0x400, code), (SOUND + 0x500, words(0x60FE))],
		writes=[(SMPC_COMREG, 1, 6)])


def cd(*cr):
	return [(CD + 0x18 + 4 * i, 2, value) for i, value in enumerate(cr)]


END_TABLE = table(0x8000)
# kind: (the ROM that raises it, the ROM that doesn't, what its line says, the run's options)
CASES = {
	"vdp1-bad-command": [
		(boot(copies=[(VDP1_VRAM, table(0x000C) + END_TABLE)], writes=DRAW, sync=True),
			boot(copies=[(VDP1_VRAM, table(0x0004) + END_TABLE)], writes=DRAW, sync=True), "of an undefined type", []),
		(boot(copies=[(VDP1_VRAM, table(0x5000, 0))], writes=DRAW, sync=True),
			boot(copies=[(VDP1_VRAM, table(0x4000) + END_TABLE)], writes=DRAW, sync=True), "a VDP1 command list that loops", [])],
	"vdp1-overload": [(boot(copies=[(VDP1_VRAM, polygons(24))], writes=DRAW, sync=True),
		boot(copies=[(VDP1_VRAM, polygons(1))], writes=DRAW, sync=True), "not drawn by the frame's change", [])],
	"dma-vdp1-list": [(boot(copies=[(VDP1_VRAM, polygons(24))], writes=DRAW + dma(WRAM, VDP1_VRAM + 20 * 32, 32), sync=True),
		boot(copies=[(VDP1_VRAM, polygons(24))], writes=DRAW + dma(WRAM, VDP1_VRAM + 0x70000, 32), sync=True),
		"over a VDP1 command table", [])],
	"vram-out-of-range": [(boot(writes=[(VDP2 + 0xAC, 2, 4), (VDP2, 2, 0x8000)]),
		boot(writes=[(VDP2 + 0xAC, 2, 3), (VDP2, 2, 0x8000)]), "the back screen's table starts past", [])],
	"scu-dsp-undefined": [(boot(writes=dsp(0x1C000000, 0xF0000000)), boot(writes=dsp(0x10000000, 0xF0000000)),
		"an SCU DSP ALU operation there is none of", [])],
	"dma-bad-transfer": [(boot(writes=dma(WRAM, WRAM + 0x1000, 32)), boot(writes=dma(WRAM, VDP1_VRAM, 32)),
		"the engine refuses", [])],
	"rom-write": [
		(boot(writes=[(0x20000100, 4, 0)]), boot(writes=[(WRAM, 4, 0)]), "a write to the boot ROM", []),
		(boot(writes=[(VDP1 + 0x10, 2, 0)]), boot(writes=[(VDP1 + 0x06, 2, 0)]), "a write to a read-only register", [])],
	"sound-ram-overrun": [(sound(words(0x3039, 0x0009, 0x0000, 0x60FE)), sound(words(0x3039, 0x0001, 0x0000, 0x60FE)),
		"the 68000 addresses past sound RAM", [])],
	"68k-dead": [(sound(words(0x4EF9, 0x0009, 0x0000)), sound(words(0x60FE)), "runs outside sound RAM", [])],
	"illegal-opcode": [(sound(words(0x4AFC)), sound(words(0x60FE)), "68000: undefined code 4AFC", [])],
	"cd-command-overlap": [(boot(writes=cd(0, 0, 0, 0) + [(CD + 0x24, 2, 0)]), boot(writes=cd(0, 0, 0, 0)),
		"before the one before it was answered", [])],
	"unknown-command": [
		(boot(writes=cd(0xAB00, 0, 0, 0)), boot(writes=cd(0, 0, 0, 0)), "a CD block command there is none of", []),
		(boot(writes=[(SMPC_COMREG, 1, 0x55)]), boot(writes=[(SMPC_COMREG, 1, 6)]), "an SMPC command outside", [])],
	"cpu-halted-or-asleep": [(boot(tail=[0x001B]), boot(), f"asleep for {ASLEEP} frames",
		["--alert-wait-frames", str(ASLEEP)])],
}


def pulses(values):
	"""Writes each of `values` to PRINB (ST-058-R2 p. 205), over and over."""
	a = Asm()
	a.load(1, VDP2 + 0xFA)
	a.label("loop")
	for value in values:
		a.op(0xE000 | value)            # MOV #value,R0
		a.write(2, 0, 1)
	a.branch(0xA000, "loop")
	return a.rom()


CASES["pulse"] = [(pulses((5, 0)), pulses((0, 0)), "put back within a frame", ["--alert", "pulse=log"])]


def main():
	emulator, work = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
	work.mkdir(parents=True, exist_ok=True)
	cue = disc(work)
	failures = 0

	def check(ok, what, log=""):
		nonlocal failures
		print(("ok    " if ok else "FAIL  ") + what)
		if not ok:
			failures += 1
			print(log[-2000:])

	def run(rom, options, tag):
		(work / f"{tag}.bin").write_bytes(rom)
		done = subprocess.run([str(emulator), str(cue), str(FRAMES), str(work / f"{tag}.bin"), "--log", "--alerts", *options],
			capture_output=True, text=True, errors="replace", timeout=300)
		return done, [line for line in done.stderr.splitlines() if re.match(r"chevoz f=\d+: alert \d+, ", line)]

	for kind, cases in CASES.items():
		for n, (raising, control, words_said, options) in enumerate(cases):
			done, alerts = run(raising, options, f"{kind}-{n}")
			check(done.returncode == 0 and any(f", {kind}: " in line and words_said in line for line in alerts),
				f"{kind}: {words_said}", done.stderr)
			done, alerts = run(control, options, f"{kind}-{n}-control")
			check(done.returncode == 0 and not any(f", {kind}: " in line for line in alerts),
				f"{kind}: control, not raised", done.stderr)
	done, alerts = run(pulses((5, 0)), [], "pulse-off")
	check(done.returncode == 0 and not any(", pulse: " in line for line in alerts), "pulse is off until asked for", done.stderr)
	print("FAILED: %d" % failures if failures else "alert kinds: all checks passed")
	return 1 if failures else 0


if __name__ == "__main__":
	sys.exit(main())
