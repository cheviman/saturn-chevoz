#
#    Name:         line_registers.py
#    Description:  The split of #339 as a run shows it: a boot ROM written here draws line_registers.cpp's picture by
#                  itself (NBG0's striped bitmap over two colour RAM pages and a VDP1 polygon) and writes CRAOFA,
#                  CRAOFB, CLOFSL, PRINA and SCXIN0 from the SCU's timer 0 on line 105, writing them back at
#                  V-Blank-IN. chevoz_headless's --png must be the unsplit first values' picture above line 105 and
#                  the second values' from it on; --frame-hashes the same with the composing thread and in line. The
#                  control writes nothing from the timer: its picture is the first values'.
#                  Usage: line_registers.py <chevoz_headless> <work folder>
#    Version:      0.1.0
#    Created:      26-12-2026
#    Modified:     26-12-2026
#    Author:       Sebastian Toyos
#
import struct
import subprocess
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "debug"))
from alerts import Asm, disc

LINE, NEVER = 105, 0x3FF                    # NEVER: past the field's lines
FRAMES = 60
WIDTH, HEIGHT = 320, 224
VDP2, VDP2_VRAM, CRAM = 0x25F80000, 0x25E00000, 0x25F00000      # ST-058-R2
VDP1_REGS, VDP1_VRAM = 0x25D00000, 0x25C00000                   # ST-013-R3
T0C, T1MD, IST = 0x25FE0090, 0x25FE0098, 0x25FE00A4             # SCU User's Manual
VBLANK_IN, TIMER0 = 0x01, 0x08                                  # IST's bits
BITMAP_AT, SETUP_AT, BLANK_AT, DISPLAY_AT = 0x20000, 0x8000, 0x9000, 0x9100    # in the ROM
# CRAOFA, CRAOFB, CLOFSL, PRINA, SCXIN0 (ST-058-R2): the frame's start and from the timer on
REGISTERS = (0xE4, 0xE6, 0x112, 0xF8, 0x70)
FIRST = (0x0000, 0x0000, 0x0000, 0x0007, 0x0000)
THEN = (0x0001, 0x0010, 0x0001, 0x0005, 0x0003)


def setup(start):
	"""The writes of the scene, (address, 16 bits)."""
	out = [(VDP2 + r, v) for r, v in ((0x00, 0x8000), (0x0E, 0x1000), (0x10, 0x44FF), (0x12, 0xFFFF))]
	out += [(VDP2 + r, 0xFFFF) for r in range(0x14, 0x20, 2)]
	out += [(VDP2 + r, v) for r, v in ((0x20, 0x0001), (0x28, 0x0012), (0xAC, 0x0003), (0xAE, 0), (0x110, 0x0001),
		(0x11A, 0x0040), (0xF0, 0x0006))]
	out += [(VDP2 + r, v) for r, v in zip(REGISTERS, start)]
	out += [(VDP2_VRAM + 0x60000, 0x1000)]                      # the back screen's colour
	out += [(CRAM + i * 2, i * 2) for i in range(16)]           # page 0: reds
	out += [(CRAM + (0x100 + i) * 2, (i * 2) << 5) for i in range(16)]      # page 1: greens
	# A polygon of colour code 5 over x 200-215: system clip, local coordinates, the polygon, the end (ST-013-R3 7).
	commands = [[0x0009, 0, 0, 0, 0, 0, 0, 0, 0, 0, WIDTH - 1, HEIGHT - 1],
		[0x000A],
		[0x0004, 0, 0x00C0, 5, 0, 0, 200, 0, 215, 0, 215, HEIGHT - 1, 200, HEIGHT - 1],
		[0x8000]]
	for n, words in enumerate(commands):
		out += [(VDP1_VRAM + n * 32 + i * 2, w) for i, w in enumerate(words + [0] * (16 - len(words)))]
	# One-cycle mode: the whole area erased to 0 and drawn again each frame (TVMR 0, FBCR 0, PTMR 2).
	out += [(VDP1_REGS + r, v) for r, v in ((0x00, 0), (0x02, 0), (0x06, 0), (0x08, 0), (0x0A, (WIDTH // 8) << 9 | HEIGHT - 1),
		(0x04, 2))]
	return out


def rom(line, display, start=FIRST):
	a = Asm()

	def table(at, count, label):
		"""Writes `count` (address, value) pairs from the ROM at `at`, as words."""
		a.load(1, at)
		a.load(3, count)
		a.label(label)
		a.op(0x6416)                    # MOV.L @R1+,R4
		a.op(0x6016)                    # MOV.L @R1+,R0
		a.write(2, 0, 4)
		a.op(0x4310)                    # DT R3
		a.branch(0x8B00, label)         # BF

	def long(address, value):
		a.load(1, address)
		a.load(0, value)
		a.write(4, 0, 1)

	def wait(bit, label):
		a.load(1, IST)
		a.label(label)
		a.read(4, 1, 0)
		a.op(0xC800 | bit)              # TST #bit,R0
		a.branch(0x8900, label)         # BT: while the bit is 0
		long(IST, ~bit & 0xFFFFFFFF)

	a.load(1, BITMAP_AT)
	a.load(2, VDP2_VRAM)
	a.load(3, 512 * 256 // 4)
	a.label("copy")
	a.op(0x6016)                        # MOV.L @R1+,R0
	a.write(4, 0, 2)
	a.op(0x7204)                        # ADD #4,R2
	a.op(0x4310)                        # DT R3
	a.branch(0x8B00, "copy")
	writes = setup(start)
	table(SETUP_AT, len(writes), "setup")
	long(T0C, line)
	long(T1MD, 1)
	long(IST, 0)
	a.label("top")
	wait(VBLANK_IN, "blank")
	table(BLANK_AT, len(REGISTERS), "back")
	long(IST, ~TIMER0 & 0xFFFFFFFF)
	if line != NEVER:
		wait(TIMER0, "timer")
		table(DISPLAY_AT, len(REGISTERS), "then")
	a.branch(0xA000, "top")
	out = bytearray(a.rom())
	for at, pairs in ((SETUP_AT, writes), (BLANK_AT, [(VDP2 + r, v) for r, v in zip(REGISTERS, start)]),
			(DISPLAY_AT, [(VDP2 + r, v) for r, v in zip(REGISTERS, display)])):
		struct.pack_into(">%dI" % (len(pairs) * 2), out, at, *(x for pair in pairs for x in pair))
	for y in range(256):                # NBG0: stripes of 13 colours, a transparent hole at x 208-215
		out[BITMAP_AT + y * 512:BITMAP_AT + (y + 1) * 512] = bytes(0 if 208 <= x < 216 else 1 + (x + y // 16) % 13
			for x in range(512))
	return bytes(out)


def rows_of(png):
	"""The picture's rows of an 8-bit PNG written with no filter or with any of the five."""
	data, at, idat = png.read_bytes(), 8, b""
	while at < len(data):
		length, kind = struct.unpack_from(">I4s", data, at)
		if kind == b"IHDR":
			width, height, depth, colour = struct.unpack_from(">IIBB", data, at + 8)
		if kind == b"IDAT":
			idat += data[at + 8:at + 8 + length]
		at += length + 12
	assert (width, height, depth) == (WIDTH, HEIGHT, 8)
	step = {2: 3, 6: 4}[colour]
	raw, out, before = zlib.decompress(idat), [], bytearray(width * step)
	for y in range(height):
		kind, line = raw[y * (width * step + 1)], bytearray(raw[y * (width * step + 1) + 1:(y + 1) * (width * step + 1)])
		for i in range(len(line)):
			left, up, corner = line[i - step] if i >= step else 0, before[i], before[i - step] if i >= step else 0
			p = left + up - corner
			paeth = min((abs(p - left), 0, left), (abs(p - up), 1, up), (abs(p - corner), 2, corner))[2]
			line[i] = (line[i] + (0, left, up, (left + up) // 2, paeth)[kind]) & 0xFF
		out.append(bytes(line))
		before = line
	return out


def main():
	emulator, work = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
	work.mkdir(parents=True, exist_ok=True)
	cue = disc(work)
	failures = []

	def check(ok, what, log=""):
		print(("ok    " if ok else "FAIL  ") + what)
		if not ok:
			failures.append(what)
			print(log[-3000:])

	def run(name, line, display, *options, start=FIRST):
		(work / f"{name}.bin").write_bytes(rom(line, display, start))
		png, hashes = work / f"{name}.png", work / f"{name}.hashes"
		done = subprocess.run([str(emulator), str(cue), str(FRAMES), str(work / f"{name}.bin"), "--png", str(png),
			"--frame-hashes", str(hashes), *options], capture_output=True, text=True, errors="replace", timeout=300)
		check(done.returncode == 0, f"{name}: runs", done.stderr)
		return rows_of(png), [line.split()[1] for line in hashes.read_text().splitlines()]

	first, first_hashes = run("first", NEVER, FIRST)
	# The second values all frame: the same program with them written at every V-Blank-IN.
	then, _ = run("then", NEVER, THEN, start=THEN)
	split, split_hashes = run("split", LINE, THEN)
	inline, inline_hashes = run("inline", LINE, THEN, "--compose-inline")
	control, control_hashes = run("control", LINE, FIRST)
	check(all(first[y] != then[y] for y in (0, HEIGHT - 1)), "the two sets of values give two pictures, top and bottom")
	check(split[:LINE] == first[:LINE], "lines 0 to 104 are the first values'")
	check(split[LINE:] == then[LINE:], "lines 105 to 223 are the values' written from timer 0")
	check(split_hashes[-1] != first_hashes[-1], "the frame's hash is the split picture's")
	check(split == inline and split_hashes == inline_hashes, "the composing thread and --compose-inline agree")
	check(control == first and control_hashes == first_hashes, "control: the timer writing the same values changes nothing")
	print(f"{len(failures)} failed")
	return 1 if failures else 0


if __name__ == "__main__":
	sys.exit(main())
