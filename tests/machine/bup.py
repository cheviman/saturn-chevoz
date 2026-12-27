#!/usr/bin/env python3
"""
Name:         bup.py
Description:  The backup library of chevoz's own boot ROM (#361, firmware/bootrom/backup.c), with no console BIOS and
              no SDK: a disc made here makes each function's calls (bup_program.c runs the script this writes) on the
              console's backup memory and a backup cartridge, and every answer and every byte of the images is checked.
              The expected values are not this ROM's: they are what the US BIOS 1.01a answered and wrote for the same
              kind of calls in chevoz (#361), as arithmetic on the layout.
Version:      0.1.0
Created:      27-12-2026
Modified:     27-12-2026
Author:       Sebastian Toyos

Usage: bup.py <chevoz_headless> <chevoz-bootrom.bin> <sh2eb-elf-gcc> <sh2eb-elf-objcopy> <work folder>
"""

import datetime
import shutil
import struct
import sys
from pathlib import Path

import bootrom

OPS = {"init": 1, "select": 2, "format": 3, "status": 4, "write": 5, "read": 6, "delete": 7, "dir": 8, "verify": 9,
	"dateget": 10, "dateset": 11}
SIGNATURE = b"BackUpRam Format"
# bup.h's statuses.
OK, NOT_CONNECTED, UNFORMATTED, NO_SPACE, NOT_FOUND, FOUND, NO_MATCH, BROKEN = 0, 1, 2, 4, 5, 6, 7, 8
INTERNAL, CART, SERIAL = 0, 1, 2
# The memories: blocks and bytes of each (#35, the console's status call).
SIZES = {"int": (512, 64), "backup-4m": (1024, 512), "backup-32m": (4096, 1024)}

failures = []
checks = 0


def check(ok, what):
	global checks
	checks += 1
	if not ok:
		failures.append(what)
		print("FAIL " + what)


def data(n, seed):
	"""bup_program.c's data_byte."""
	return bytes((i * 7 + (i >> 8) * 13 + (i >> 16) * 29 + seed) & 0xFF for i in range(n))


class Memory:
	"""A memory as the layout has it, one byte of it a byte here."""

	def __init__(self, kind, formatted=True):
		self.blocks, self.block = SIZES[kind]
		self.bytes = bytearray(self.blocks * self.block)
		if formatted:
			self.format()

	def format(self):
		self.bytes[:] = bytes(len(self.bytes))
		self.bytes[:self.block] = SIGNATURE * (self.block // len(SIGNATURE))

	def save(self, name, blocks, size, seed, comment=b"", language=0, date=0):
		stream = (name.ljust(11, b"\0") + bytes([language]) + comment.ljust(10, b"\0") + struct.pack(">II", date, size) +
			b"".join(struct.pack(">H", b) for b in blocks[1:]) + b"\0\0" + data(size, seed))
		per = self.block - 4
		assert len(blocks) == (len(stream) + per - 1) // per, (name, blocks, len(stream))
		for i, b in enumerate(blocks):
			self.bytes[b * self.block:(b + 1) * self.block] = (struct.pack(">I", 0 if i else 0x80000000) +
				stream[i * per:(i + 1) * per].ljust(per, b"\0"))

	def delete(self, block):
		self.bytes[block * self.block:block * self.block + 4] = bytes(4)


class Script:
	"""The calls, and what each must answer."""

	def __init__(self):
		self.calls, self.wanted = [], []
		self.call("init", want=None)

	def call(self, op, device=INTERNAL, a=0, b=0, c=0, date=0, name=b"", comment=b"", language=0, want=None):
		self.calls.append(struct.pack(">6I12s11sB", OPS[op], device, a, b, c, date, name, comment, language))
		self.wanted.append(want)

	def simple(self, op, result, device=INTERNAL, **kw):
		self.call(op, device, want=f"{op} {result:08X}", **kw)

	def status(self, device, bytes_, result, total=(0, 0, 0), rest=None):
		"""bup_stat_t's six words; A5A5A5A5 where the call writes nothing."""
		words = list(total if result != NOT_CONNECTED else [0xA5A5A5A5] * 3)
		words += rest if rest is not None else [0xA5A5A5A5] * 3
		self.call("status", device, a=bytes_, want="status " + " ".join(f"{w:08X}" for w in [result] + words))

	def space(self, device, kind, free, bytes_=0):
		"""A status of a formatted memory with `free` blocks: in n of them fit n * (block - 6) - 30 bytes."""
		blocks, block = SIZES[kind]
		per = block - 6
		need = max(1, ((bytes_ + 30 + per - 1) & 0xFFFFFFFF) // per)
		self.status(device, bytes_, OK, (blocks * block, blocks, block),
			[free * per - 30 if free else 0, free, free // need])

	def write(self, device, name, size, seed, result, mode=0, comment=b"", language=0, date=0):
		# The library writes nothing back into the program's entry.
		entry = struct.pack(">12s11sBIIHH", name, comment, language, date, size, 0, 0)
		self.call("write", device, a=size, b=seed, c=mode, date=date, name=name, comment=comment, language=language,
			want=f"write {result:08X} {entry.hex().upper()}")

	def read(self, device, name, size, seed, result=OK, past=0, wrong=None):
		# The program fills its buffer with EEH before the call: what a failed read leaves differs from the file
		# wherever the file's byte isn't that.
		if wrong is None:
			wrong = 0 if result == OK else sum(x != 0xEE for x in data(size, seed))
		self.call("read", device, a=size, b=seed, name=name, want=f"read {result:08X} {wrong:08X} {past:08X}")

	def verify(self, device, name, size, seed, result=OK, flip=0):
		self.simple("verify", result, device, a=size, b=seed, c=flip, name=name)

	def dir(self, device, query, room, files, total=None, block=64):
		"""files: (name, size, comment, language, date) the call writes, in order; total: all that match."""
		total = len(files) if total is None else total
		n = -total if total > room else total
		entries = b""
		for name, size, comment, language, date in files:
			need = max(1, (size + 30 + block - 7) // (block - 6))
			entries += struct.pack(">12s11sBIIH", name, comment, language, date, size, need) + b"\xA5\xA5"
		entries += b"\xA5" * 36		# the one past the last, untouched
		hexes = " ".join(entries[i:i + 36].hex().upper() for i in range(0, len(entries), 36))
		self.call("dir", device, a=room, name=query, want=f"dir {n & 0xFFFFFFFF:08X} {hexes}")


def interleaved(memory, even):
	return bytes(b for x in memory for b in (even, x))


def run(args, tag, script, cart="backup-4m", images=(), extra=()):
	"""One run: images: (name, bytes) loaded; returns the images after it."""
	headless, rom, code, work = args
	folder = work / tag
	shutil.rmtree(folder, ignore_errors=True)
	folder.mkdir(parents=True)
	for name, content in images:
		(folder / name).write_bytes(content)
	file = code.ljust(bootrom.PATTERN_AT - bootrom.PROGRAM_AT, b"\0") + b"".join(script.calls) + bytes(48)
	cue = bootrom.disc(folder, "bup", b"SEGA SEGASATURN ", file)
	options = ["--cart", cart, "--backup", str(folder / "int.bin"), *extra]
	if cart != "none":
		options += ["--cart-backup", str(folder / "cart.bin")]
	text, log = bootrom.boot(headless, rom, cue, "DONE", options)
	lines = text.split("\n")
	got = {}
	for line in lines:
		head, _, rest = line.partition(" ")
		if len(head) == 3:
			got[int(head, 16)] = rest
	for i, want in enumerate(script.wanted):
		if want is not None:
			check(got.get(i) == want, f"{tag}, call {i}: {got.get(i)!r}, not {want!r}")
	ended = "DONE" in lines
	check(ended, f"{tag}: the program ran to its end")
	if not ended:
		print(log[-2000:])
	out = {name: (folder / name).read_bytes() if (folder / name).is_file() else b"" for name in ("int.bin", "cart.bin")}
	out["init"] = got.get(0, "")
	return out


def same_image(tag, got, memory, even):
	want = interleaved(memory.bytes, even)
	differ = [i for i in range(min(len(got), len(want))) if got[i] != want[i]]
	check(len(got) == len(want) and not differ,
		f"{tag}: the image: {len(got)} bytes, {len(differ)} differ from byte {differ[0] if differ else 0:X}")


def table(devices):
	"""The init's 12 bytes, three of (device + 1 or 0, partitions), and what it leaves alone."""
	return "init " + b"".join(struct.pack(">HH", *d) for d in devices).hex().upper() + "A5" * 12


def test_files(args):
	"""Unformatted memories, the format, and files written, listed, read, verified, deleted and written over."""
	s = Script()
	for device, kind in ((INTERNAL, "int"), (CART, "backup-4m")):
		blocks, block = SIZES[kind]
		s.status(device, 100, UNFORMATTED, (blocks * block, blocks, block))
		s.dir(device, b"", 4, [])
		s.read(device, b"X", 4, 1, UNFORMATTED)
		s.simple("delete", UNFORMATTED, device, name=b"X")
		s.verify(device, b"X", 4, 1, UNFORMATTED)
		s.write(device, b"X", 4, 1, UNFORMATTED)
		s.simple("select", OK, device)
		s.simple("format", OK, device)
	s.status(SERIAL, 0, NOT_CONNECTED)
	s.simple("select", NOT_CONNECTED, SERIAL)
	s.simple("format", NOT_CONNECTED, SERIAL)

	m = Memory("int")
	a = dict(comment=b"FIRST FILE", language=1, date=0x01020304)
	s.space(INTERNAL, "int", 510)
	s.read(INTERNAL, b"A", 4, 1, NOT_FOUND)
	for name, seed, blocks, extra in ((b"A", 1, [2, 3, 4], a), (b"BB", 2, [5, 6, 7], {}), (b"CCCCCCCCCCC", 3, [8, 9, 10], {})):
		s.write(INTERNAL, name, 100, seed, OK, **extra)
		m.save(name, blocks, 100, seed, **extra)
	s.write(INTERNAL, b"A", 5, 9, FOUND, mode=1)
	s.simple("delete", OK, name=b"BB")
	m.delete(5)
	s.simple("delete", NOT_FOUND, name=b"BB")
	s.simple("delete", NOT_FOUND, name=b"")
	# The lowest free blocks: D takes the first of BB's, E the rest of them and on past C.
	s.write(INTERNAL, b"D", 20, 4, OK)
	m.save(b"D", [5], 20, 4)
	s.write(INTERNAL, b"E", 200, 5, OK)
	m.save(b"E", [6, 7, 11, 12], 200, 5)
	# Written over: the old one goes first, so D, longer now, begins where it did.
	s.write(INTERNAL, b"D", 150, 7, OK)
	m.save(b"D", [5, 13, 14, 15], 150, 7)
	listed = [(b"A", 100, b"FIRST FILE", 1, 0x01020304), (b"D", 150, b"", 0, 0), (b"E", 200, b"", 0, 0),
		(b"CCCCCCCCCCC", 100, b"", 0, 0)]
	s.dir(INTERNAL, b"", 8, listed)
	s.dir(INTERNAL, b"", 1, listed[:1], total=4)
	s.dir(INTERNAL, b"", 0, [], total=4)
	s.dir(INTERNAL, b"CC", 4, listed[3:])
	s.dir(INTERNAL, b"ZZ", 4, [])
	s.read(INTERNAL, b"A", 100, 1)
	s.read(INTERNAL, b"D", 150, 7)
	s.read(INTERNAL, b"CC", 4, 1, NOT_FOUND)
	s.verify(INTERNAL, b"E", 200, 5)
	s.verify(INTERNAL, b"E", 200, 5, NO_MATCH, flip=200)
	s.verify(INTERNAL, b"Z", 4, 1, NOT_FOUND)
	s.space(INTERNAL, "int", 496)
	for bytes_ in (28, 29, 86, 87, 496 * 58 - 30, 496 * 58 - 29, 0xFFFFFFFF):
		s.space(INTERNAL, "int", 496, bytes_)
	# A name's 11 bytes go in as they are, past a 0 too, and are compared as a string.
	s.write(INTERNAL, b"Q\0XY", 1, 1, OK, comment=b"c\0z", language=200, date=0xFFFFFFFF)
	m.save(b"Q\0XY", [16], 1, 1, comment=b"c\0z", language=200, date=0xFFFFFFFF)
	s.verify(INTERNAL, b"Q", 1, 1)

	c = Memory("backup-4m")
	s.write(CART, b"BIG", 100000, 7, OK)
	c.save(b"BIG", list(range(2, 200)), 100000, 7)
	s.read(CART, b"BIG", 100000, 7)
	s.verify(CART, b"BIG", 100000, 7, NO_MATCH, flip=100000)
	s.space(CART, "backup-4m", 824, 476)
	s.space(CART, "backup-4m", 824, 477)
	s.dir(CART, b"B", 4, [(b"BIG", 100000, b"", 0, 0)], block=512)

	out = run(args, "files", s, extra=["--unformatted"])
	check(out["init"].endswith(table([(1, 1), (2, 1), (0, 0)])), f"files: the init's table: {out['init']}")
	same_image("files, internal", out["int.bin"], m, 0x00)
	same_image("files, cartridge", out["cart.bin"], c, 0xFF)
	return out


def test_full(args):
	"""A full memory, on the cartridge of 1,024-byte blocks too."""
	s = Script()
	m = Memory("int")
	full = 510 * 58 - 30
	s.write(INTERNAL, b"A", full + 1, 1, NO_SPACE)
	s.write(INTERNAL, b"A", full, 1, OK)
	s.space(INTERNAL, "int", 0)
	s.write(INTERNAL, b"B", 0, 1, NO_SPACE)
	s.write(INTERNAL, b"A", full, 2, OK)		# its own blocks count
	m.save(b"A", list(range(2, 512)), full, 2)
	s.read(INTERNAL, b"A", full, 2)
	# Written over with one byte too many: no space, and the file that was there is gone.
	s.write(INTERNAL, b"A", full + 1, 3, NO_SPACE)
	m.delete(2)
	s.read(INTERNAL, b"A", 4, 2, NOT_FOUND)
	s.space(INTERNAL, "int", 510)

	c = Memory("backup-32m")
	s.space(CART, "backup-32m", 4094)
	s.write(CART, b"Z", 3000, 8, OK)
	c.save(b"Z", [2, 3, 4], 3000, 8)
	s.space(CART, "backup-32m", 4091)
	out = run(args, "full", s, cart="backup-32m")
	same_image("full, internal", out["int.bin"], m, 0x00)
	same_image("full, cartridge", out["cart.bin"], c, 0xFF)


def test_no_cartridge(args):
	s = Script()
	s.status(CART, 0, NOT_CONNECTED)
	s.simple("select", OK, CART)
	s.simple("format", NOT_CONNECTED, CART)
	s.write(CART, b"X", 4, 1, NOT_CONNECTED)
	s.read(CART, b"X", 4, 1, NOT_CONNECTED)
	s.simple("delete", NOT_CONNECTED, CART, name=b"X")
	s.verify(CART, b"X", 4, 1, NOT_CONNECTED)
	s.dir(CART, b"", 4, [])
	out = run(args, "nocart", s, cart="none")
	check(out["init"].endswith(table([(1, 1), (0, 1), (0, 0)])), f"nocart: the init's table: {out['init']}")


def test_damaged(args):
	"""Images made here: a list that names a block the memory lacks, one that never ends, a size past the list, a
	signature at another place and none, and what makes a block a save's first."""
	def two():
		m = Memory("int")
		m.save(b"A", [2, 3, 4, 5], 200, 1)
		m.save(b"B", [6], 10, 2)
		return m

	listing = 2 * 64 + 4 + 30
	cases = []
	for tag, at, value, result in (("range", listing + 2, b"\x0F\xFF", BROKEN), ("loop", None, None, BROKEN),
			("size", 2 * 64 + 4 + 26, struct.pack(">I", 10000), OK), ("header", 2 * 64, b"\x80\0\0\1", OK),
			("deleted", 2 * 64, b"\0\0\0\1", NOT_FOUND), ("long", 2 * 64, b"\xFF\xFF\xFF\xFF", OK), ("signature", 0, bytes(3) + SIGNATURE + bytes(45), OK),
			("unformatted", 0, (b"x" + SIGNATURE[1:]) * 4, UNFORMATTED)):
		m = two()
		# The blocks a status counts free: 510 less each save's first and its list's entries up to one out of the
		# memory.
		free = {"range": 507, "loop": 495, "deleted": 509}.get(tag, 505)
		if tag == "loop":
			# 13 entries naming block 3, and past them the file's own bytes.
			m.bytes[listing:listing + 26] = b"\x00\x03" * 13
			m.bytes[3 * 64 + 4:4 * 64] = b"\x00\x03" * 30
		else:
			m.bytes[at:at + len(value)] = value
		s = Script()
		if result != UNFORMATTED:
			s.space(INTERNAL, "int", free)
		# A size past what its four blocks hold: the read copies the 202 bytes they do, and says OK.
		past = 2 if tag == "size" else 0
		# The broken list's read has copied what came before the block it can't follow: 82 bytes of 200.
		s.read(INTERNAL, b"A", 200, 1, result, past=past, wrong=sum(x != 0xEE for x in data(200, 1)[82:])
			if tag == "range" else None)
		s.verify(INTERNAL, b"A", 200, 1, OK if tag == "size" else result)
		s.read(INTERNAL, b"B", 10, 2, UNFORMATTED if result == UNFORMATTED else OK)
		if result == BROKEN:
			# The broken save is still there to delete, and after it the memory takes a new one.
			s.simple("delete", OK, name=b"A")
			s.write(INTERNAL, b"N", 30, 4, OK)
			s.read(INTERNAL, b"N", 30, 4)
		if tag == "long":
			s.simple("delete", OK, name=b"A")
		out = run(args, "damaged-" + tag, s, cart="none", images=[("int.bin", interleaved(m.bytes, 0))])
		if tag == "long":
			# Delete takes bit 31 alone.
			m.bytes[2 * 64] = 0x7F
			same_image("damaged-long", out["int.bin"], m, 0x00)


def test_dates(args):
	s = Script()
	origin = datetime.datetime(1980, 1, 1)

	def minutes(*when):
		return int((datetime.datetime(*when) - origin).total_seconds()) // 60

	def pair(when, date=None):
		"""A date both ways; the week's day from Sunday's 0."""
		value = minutes(*when) if date is None else date
		year, month, day, hour, minute = when
		week = datetime.date(year, month, day).isoweekday() % 7
		out = bytes([year - 1980, month, day, hour, minute, week])
		s.call("dateget", a=value, want=f"dateget {value:08X} {out.hex().upper()}A5A5")
		set_(year - 1980, month, day, hour, minute, value)

	def set_(year, month, day, hour, minute, value):
		a, b = year << 24 | month << 16 | day << 8 | hour, minute << 24
		s.call("dateset", a=a, b=b, want=f"dateset {a:08X} {b:08X} {value & 0xFFFFFFFF:08X}")

	for when in ((1980, 1, 1, 0, 0), (1980, 2, 29, 23, 59), (1980, 3, 1, 0, 0), (1980, 12, 31, 23, 59), (1981, 1, 2, 0, 0),
			(1982, 1, 1, 0, 0), (1984, 1, 1, 12, 30), (2000, 2, 29, 0, 0), (2026, 12, 27, 13, 45), (2099, 12, 31, 23, 59)):
		pair(when)
	# 2100 is a leap year to the library, but not to its day of the week.
	s.call("dateget", a=0x03C45BA0, want="dateget 03C45BA0 78021D000001A5A5")
	s.call("dateget", a=0x03C46140, want="dateget 03C46140 780301000001A5A5")
	# The second year's first day, as the console's gives it.
	s.call("dateget", a=366 * 1440, want=f"dateget {366 * 1440:08X} 000C20000004A5A5")
	s.call("dateget", a=367 * 1440, want=f"dateget {367 * 1440:08X} 010102000005A5A5")
	set_(120, 2, 29, 0, 0, 0x03C45BA0)
	# Fields out of range are added as they are; month 13 adds no days.
	set_(0, 1, 0, 0, 0, -1440)
	set_(0, 1, 32, 0, 0, 31 * 1440)
	set_(0, 1, 1, 24, 60, 1500)
	set_(0, 13, 1, 0, 0, 0)
	run(args, "dates", s, cart="none")


def main():
	headless, rom, gcc, objcopy, work = sys.argv[1:]
	work = Path(work)
	work.mkdir(parents=True, exist_ok=True)
	args = (headless, rom, bootrom.compile_program(gcc, objcopy, work, "bup_program.c"), work)
	for test in (test_files, test_full, test_no_cartridge, test_damaged, test_dates):
		test(args)
	print(f"{checks - len(failures)} of {checks} checks pass")
	return 1 if failures else 0


if __name__ == "__main__":
	sys.exit(main())
