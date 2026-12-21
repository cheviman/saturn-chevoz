"""
 *    Name:         symbols.py
 *    Description:  #291's measure: the MCP resolves symbols and lines through the ELF it was given, the
 *                  same way sh2eb-elf-nm and gdb's `info line` do. A symbol breakpoint, a line breakpoint
 *                  and a read by symbol are checked against nm's addresses and gdb's line starts; the
 *                  breakpoints are then hit and the machine stops where gdb says the line starts. An ELF
 *                  that is not the one loaded, a symbol that is not there, a line with no code, a CPU
 *                  without SH-2 code, a stale ELF: all refused. With --sample, the SDK program's own ELF
 *                  is used the same way through the BIOS.
 *                  #303: with a disc loaded, the ELF given is checked against the disc's 1st-read file at
 *                  the IP.BIN's 1st read address: target.c linked there (gdb/disc.ld) is put on a disc folder,
 *                  and its symbols and lines resolve as nm and gdb say; another build's ELF, and the same ELF
 *                  against a 1st read address moved, are refused. With --disc, the SDK program's disc
 *                  (.cue) is loaded with its ELF given, and main is broken on through the BIOS.
 *                  #309: with --sample, every line of the program's main.c is set as a breakpoint and
 *                  checked against gdb's `info line`: a line with code at gdb's start, a line gdb says has
 *                  no code refused.
 *    Version:      0.1.2
 *    Created:      21-12-2026
 *    Modified:     21-12-2026 (0.1.2: #309, every line of the sample's main.c)
 *    Author:       Sebastian Toyos
"""

import argparse
import os
import re
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mcp
import gdb as gdb_test             # tests/debug/gdb.py: build_rom, target.c as its boot ROM

HERE = os.path.dirname(os.path.abspath(__file__))
SOURCE_DIR = os.path.join(HERE, "gdb")
# nm's text, data and read-only symbols; the underscore is the C name's, the dot a compiler's suffix.
KINDS = "TtDdBbRr"
LINE_START = re.compile(r'Line (\d+) of "[^"]+"\s+starts at address 0x([0-9a-f]+)')
NO_CODE = re.compile(r'Line (\d+) of "[^"]+"\s+is at address 0x[0-9a-f]+ .*?but contains no code')
SOURCE = re.compile(r'Line \d+ of "([^"]+)"')
CHUNK = 600                         # the SDK program's run: frames at a time
FRAMES = 3600                       # the SDK program's run: frames altogether


def nm_symbols(nm, elf):
	"""{name: (address, size)} of nm's defined symbols, without their leading underscore."""
	out = subprocess.run([nm, "-S", "--defined-only", elf], capture_output=True, text=True)
	if out.returncode != 0:
		raise mcp.Failure("nm %s: %s" % (elf, out.stderr.strip()))
	syms = {}
	dropped = set()
	for line in out.stdout.splitlines():
		fields = line.split()
		if len(fields) == 4:
			address, size, kind, name = fields
		elif len(fields) == 3:
			address, kind, name = fields
			size = "0"
		else:
			continue
		if kind not in KINDS or not name.startswith("_") or "." in name:
			continue
		try:
			at = int(address, 16)
			how_much = int(size, 16)
		except ValueError:
			continue
		name = name[1:]
		if name in syms and syms[name][0] != at:
			dropped.add(name)
		syms[name] = (at, how_much)
	for name in dropped:
		del syms[name]
	return syms


def gdb_lines(gdb, elf, file, numbers):
	"""{line: address or None} of gdb's `info line file:line` over the numbers given."""
	args = [gdb, "-batch", "-nx"]
	for n in numbers:
		args += ["-ex", "info line %s:%d" % (file, n)]
	args.append(elf)
	out = subprocess.run(args, capture_output=True, text=True)
	if out.returncode != 0:
		raise mcp.Failure("gdb %s: %s" % (elf, out.stderr.strip()))
	lines = {}
	for line in out.stdout.splitlines():
		m = LINE_START.search(line)
		if m:
			lines[int(m.group(1))] = int(m.group(2), 16)
			continue
		m = NO_CODE.search(line)
		if m:
			lines[int(m.group(1))] = None
	return lines


def gdb_source(gdb, elf, file):
	"""The path gdb gives the source `file` of the ELF (`info line file:1`), and its number of lines."""
	out = subprocess.run([gdb, "-batch", "-nx", "-ex", "info line %s:1" % file, elf], capture_output=True, text=True)
	m = SOURCE.search(out.stdout)
	if out.returncode != 0 or not m:
		raise mcp.Failure("gdb %s: no source %s: %s" % (elf, file, (out.stdout + out.stderr).strip()))
	with open(m.group(1), encoding="utf-8", errors="replace") as f:
		return m.group(1), len(f.read().splitlines())


def hex8(a):
	return "%08X" % a


FIRST_READ = 0x06004000             # gdb/disc.ld's origin, the 1st read address the disc's IP.BIN gives
FIRST_READ_AT = 0xF0                # the IP.BIN's 1st read address (debug/program.cpp)


def build_disc_elf(options, work, name, defines):
	"""target.c linked at the 1st read address (gdb/disc.ld), and its bytes as objcopy -O binary gives them."""
	elf = os.path.join(work, name + ".elf")
	image = os.path.join(work, name + ".bin")
	cmd = [options.gcc, "-m2", "-mb", "-g", "-O0", "-ffreestanding", "-nostdlib", "-nostartfiles",
		"-Wl,--no-warn-rwx-segments", "-T", os.path.join(SOURCE_DIR, "disc.ld")] + ["-D" + d for d in defines]
	cmd += ["-o", elf, os.path.join(SOURCE_DIR, "target.c")]
	for c in (cmd, [options.objcopy, "-O", "binary", elf, image]):
		r = subprocess.run(c, capture_output=True, text=True)
		if r.returncode != 0:
			raise mcp.Failure(" ".join(c) + ": " + r.stdout + r.stderr)
	return elf, open(image, "rb").read()


def disc_folder(path, image, first_read):
	"""A disc folder (#15) whose 1st-read file A.BIN is `image` and whose IP.BIN says it goes at `first_read`."""
	if os.path.isdir(path):
		shutil.rmtree(path)
	mcp.disc_folder(path)
	with open(os.path.join(path, "A.BIN"), "wb") as f:
		f.write(image)
	ip = bytearray(open(os.path.join(path, "IP.BIN"), "rb").read())
	ip[FIRST_READ_AT:FIRST_READ_AT + 4] = first_read.to_bytes(4, "big")
	with open(os.path.join(path, "IP.BIN"), "wb") as f:
		f.write(ip)


def disc(options, rom, work):
	"""#303: the ELF of a disc loaded is checked against the disc's 1st-read file."""
	elf, image = build_disc_elf(options, work, "disc", [])
	control_elf, _ = build_disc_elf(options, work, "disc-control", ["CONTROL"])
	syms = nm_symbols(options.nm, elf)
	mcp.check(syms["main"][0] >= FIRST_READ and syms["reached"][0] >= FIRST_READ, "nm puts disc.elf's code at the 1st read address on")
	source = open(os.path.join(SOURCE_DIR, "target.c"), encoding="utf-8", errors="replace").read().splitlines()
	n = [i for i, text in enumerate(source, 1) if "reached();" in text][0]
	want = gdb_lines(options.gdb, elf, "target.c", [n])[n]
	folder = os.path.join(work, "disc.cd")
	disc_folder(folder, image, FIRST_READ)
	c = mcp.Client(options.headless, os.path.join(work, "disc.log"))
	c.request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
		"clientInfo": {"name": "symbols.py", "version": "0.1.1"}})
	# The boot ROM never reads the disc: what is checked is what the BIOS would read, the disc's 1st-read file.
	c.data("load", {"bios": rom, "disc": folder})
	b = c.data("add_breakpoint", {"cpu": "master", "symbol": "main", "elf": elf})
	mcp.check(b["address"] == hex8(syms["main"][0]), "with a disc loaded, its ELF's main is at nm's address", b["address"])
	c.data("remove_point", {"id": b["id"]})
	b = c.data("add_breakpoint", {"cpu": "master", "line": "target.c:%d" % n, "elf": elf})
	mcp.check(b["address"] == hex8(want), "with a disc loaded, a line of its ELF is at gdb's address", "%s %s" % (b["address"], hex8(want)))
	c.data("remove_point", {"id": b["id"]})
	r = c.data("read_memory", {"symbol": "magic_global", "elf": elf})
	mcp.check(r["address"] == hex8(syms["magic_global"][0]), "with a disc loaded, read_memory by its ELF's symbol reads at nm's address", r["address"])
	c.tool("add_breakpoint", {"cpu": "master", "symbol": "main", "elf": control_elf}, fails=True)
	print("ok control: another build's ELF given with the disc is refused")
	c.tool("add_breakpoint", {"cpu": "master", "symbol": "main"}, fails=True)
	print("ok with a disc loaded and no ELF given, a symbol is refused")
	# The same ELF and file, the IP.BIN saying the file goes elsewhere: the ELF is not what the BIOS would load.
	moved = os.path.join(work, "moved.cd")
	disc_folder(moved, image, FIRST_READ + 0x100)
	c.data("load", {"bios": rom, "disc": moved})
	c.tool("add_breakpoint", {"cpu": "master", "symbol": "main", "elf": elf}, fails=True)
	print("ok control: the ELF against a 1st read address moved is refused")
	code = c.close()
	mcp.check(code == 0, "the server ends when stdin does", "exit %s" % code)


def run(options):
	work = os.path.abspath(options.work)
	os.makedirs(work, exist_ok=True)
	elf, rom = gdb_test.build_rom(options.gcc, options.objcopy, SOURCE_DIR, work, "target", [])
	control_elf, _ = gdb_test.build_rom(options.gcc, options.objcopy, SOURCE_DIR, work, "control", ["CONTROL"])
	source = open(os.path.join(SOURCE_DIR, "target.c"), encoding="utf-8", errors="replace").read().splitlines()
	n_lines = len(source)

	syms = nm_symbols(options.nm, elf)
	mcp.check(len(syms) >= 10, "nm lists target.elf's symbols", "%d found" % len(syms))
	lines = gdb_lines(options.gdb, elf, "target.c", range(1, n_lines + 1))
	with_code = [n for n, a in lines.items() if a is not None]
	without_code = [n for n, a in lines.items() if a is None]
	mcp.check(with_code and without_code, "gdb's info line answers target.c's lines, some with code and some without", "%d lines with an address, %d without code" % (len(with_code), len(without_code)))

	c = mcp.Client(options.headless, os.path.join(work, "symbols.log"))
	c.request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
		"clientInfo": {"name": "symbols.py", "version": "0.1.0"}})
	c.data("load", {"bios": rom})

	# Every symbol: the breakpoint goes where nm puts the symbol.
	bad = []
	for name, (address, size) in sorted(syms.items()):
		b = c.data("add_breakpoint", {"cpu": "master", "symbol": name, "elf": elf})
		if b["address"] != hex8(address) or b["symbol"] != "_" + name:
			bad.append("%s: %s %r" % (name, hex8(address), b))
		c.data("remove_point", {"id": b["id"]})
	mcp.check(not bad, "every symbol breakpoint lands at nm's address", "; ".join(bad[:5]))

	# Every line of target.c: gdb's start address, and no breakpoint where gdb finds no code.
	bad = []
	for n, want in sorted(lines.items()):
		if want is None:
			c.tool("add_breakpoint", {"cpu": "master", "line": "target.c:%d" % n, "elf": elf}, fails=True)
			continue
		b = c.data("add_breakpoint", {"cpu": "master", "line": "target.c:%d" % n, "elf": elf})
		if b["address"] != hex8(want):
			bad.append("target.c:%d: %s %s" % (n, hex8(want), b["address"]))
		c.data("remove_point", {"id": b["id"]})
	mcp.check(not bad, "%d lines with code at gdb's address, %d without code refused" % (len(with_code), len(without_code)), "; ".join(bad[:5]))

	r = c.data("read_memory", {"symbol": "magic_global", "elf": elf})
	at, size = syms["magic_global"]
	mcp.check(r["length"] == size and r["address"] == hex8(at)
		and r["hex"] == c.data("read_memory", {"address": r["address"], "length": r["length"]})["hex"],
		"read_memory by symbol reads the symbol's bytes", "%s %d bytes" % (hex8(at), size))

	# The line that runs the program to its end: a breakpoint there stops the machine.
	reached = [i for i, text in enumerate(source, 1) if "reached();" in text]
	mcp.check(len(reached) == 1, "target.c runs reached(); once", "%d found" % len(reached))
	n = reached[0]
	b = c.data("add_breakpoint", {"cpu": "master", "line": "target.c:%d" % n, "elf": elf})
	state = c.data("run", {"frames": 10})
	mcp.check(state["stop"]["kind"] == "breakpoint" and state["stop"]["pc"] == b["address"] == hex8(lines[n]),
		"a breakpoint at a line stops where gdb says it starts", "%s %s" % (state["stop"]["kind"], state["stop"]["pc"]))
	c.data("remove_point", {"id": b["id"]})
	b = c.data("add_breakpoint", {"cpu": "master", "symbol": "reached", "elf": elf})
	state = c.data("run", {"frames": 10})
	mcp.check(state["stop"]["kind"] == "breakpoint" and state["stop"]["pc"] == hex8(syms["reached"][0]),
		"a breakpoint at the symbol stops at nm's address", "%s %s" % (state["stop"]["kind"], state["stop"]["pc"]))
	c.data("remove_point", {"id": b["id"]})

	# Controls: nothing but the ELF loaded may be broken on, and only on the SH-2s.
	c.tool("add_breakpoint", {"cpu": "master", "symbol": "main", "elf": control_elf}, fails=True)
	c.tool("read_memory", {"symbol": "magic_global", "elf": control_elf}, fails=True)
	print("ok control: an ELF that isn't the one loaded is refused")
	c.tool("add_breakpoint", {"cpu": "master", "symbol": "main"}, fails=True)
	print("ok no ELF given and no program loaded")
	c.tool("add_breakpoint", {"cpu": "master", "symbol": "no_such_symbol", "elf": elf}, fails=True)
	c.tool("add_breakpoint", {"cpu": "m68k", "symbol": "main", "elf": elf}, fails=True)
	c.tool("add_breakpoint", {"cpu": "master", "line": "target.c", "elf": elf}, fails=True)
	c.tool("add_breakpoint", {"cpu": "master", "address": "06004000", "symbol": "main", "elf": elf}, fails=True)
	print("ok the symbol, the CPU, the line and the address are refused as they should be")
	stale = os.path.join(work, "stale.elf")
	shutil.copyfile(elf, stale)
	b = c.data("add_breakpoint", {"cpu": "master", "symbol": "main", "elf": stale})
	c.data("remove_point", {"id": b["id"]})
	shutil.copyfile(control_elf, stale)
	# The server reads an ELF again when its time or size changes: a later time, as a build would give it, also on a
	# file system that keeps whole seconds (the two builds have the same size).
	later = os.stat(stale).st_mtime + 2
	os.utime(stale, (later, later))
	c.tool("add_breakpoint", {"cpu": "master", "symbol": "main", "elf": stale}, fails=True)
	print("ok control: the ELF rebuilt since is refused")

	code = c.close()
	mcp.check(code == 0, "the server ends when stdin does", "exit %s" % code)

	disc(options, rom, work)
	if options.sample:
		sample(options, elf, work)
	return True


def sample(options, elf, work):
	"""The same, over the SDK program's ELF, loaded through the BIOS."""
	c = mcp.Client(options.headless, os.path.join(work, "sample.log"))
	c.request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
		"clientInfo": {"name": "symbols.py", "version": "0.1.0"}})
	# #303: with --disc, the program's disc is loaded and its ELF given; else the ELF is loaded as a program.
	given = {"elf": os.path.abspath(options.sample)} if options.disc else {}
	c.data("load", {"bios": os.path.abspath(options.bios), "disc": os.path.abspath(options.disc or options.sample)})
	sample_syms = nm_symbols(options.nm, options.sample)
	mcp.check("main" in sample_syms, "nm lists the SDK program's main")
	b = c.data("add_breakpoint", dict({"cpu": "master", "symbol": "main"}, **given))
	mcp.check(b["address"] == hex8(sample_syms["main"][0]), "the program's own main is the one broken on", b["address"])
	places = [hex8(sample_syms["main"][0])]
	# #309: every line of main.c, as gdb's info line answers it: a line with code at gdb's start address, a line
	# gdb says has no code refused (the control: a refusal is only right where gdb finds no code).
	_, count = gdb_source(options.gdb, options.sample, "main.c")
	lines = gdb_lines(options.gdb, options.sample, "main.c", range(1, count + 1))
	with_code = [n for n, a in lines.items() if a is not None]
	without_code = [n for n, a in lines.items() if a is None]
	mcp.check(with_code and without_code, "gdb's info line answers the program's main.c, some lines with code and some without",
		"%d with an address, %d without code" % (len(with_code), len(without_code)))
	bad = []
	for n, want in sorted(lines.items()):
		spec = dict({"cpu": "master", "line": "main.c:%d" % n}, **given)
		try:
			if want is None:
				c.tool("add_breakpoint", spec, fails=True)
				continue
			b = c.data("add_breakpoint", spec)
		except mcp.Failure as f:
			bad.append("main.c:%d: gdb %s, %s" % (n, "no code" if want is None else hex8(want), f))
			continue
		if b["address"] != hex8(want):
			bad.append("main.c:%d: %s %s" % (n, hex8(want), b["address"]))
		c.data("remove_point", {"id": b["id"]})
	mcp.check(not bad, "the program's main.c: %d lines with code at gdb's address, %d without code refused"
		% (len(with_code), len(without_code)), "; ".join(bad[:5]))
	# The first line with code is broken on with main for the run.
	first = min(with_code)
	b = c.data("add_breakpoint", dict({"cpu": "master", "line": "main.c:%d" % first}, **given))
	places.append(hex8(lines[first]))
	# The BIOS boots from disc before the program's main, so the run goes on in chunks until one of the
	# two breakpoints stops it; the frames spent are reported when it does not.
	state = None
	done = 0
	while done < FRAMES:
		state = c.data("run", {"frames": min(CHUNK, FRAMES - done)})
		done += CHUNK
		if state["stop"]["kind"] == "breakpoint":
			break
	stop = state["stop"] if state else {}
	mcp.check(stop.get("kind") == "breakpoint" and stop.get("pc") in places,
		"the SDK program stops at main through the BIOS", "%s %s after %d frames" % (stop.get("kind"), stop.get("pc"), done))
	c.tool("add_breakpoint", {"cpu": "master", "symbol": "main", "elf": elf}, fails=True)
	print("ok control: another program's ELF is refused")
	if options.other:
		c.tool("add_breakpoint", {"cpu": "master", "symbol": "main", "elf": os.path.abspath(options.other)}, fails=True)
		print("ok control: another SDK sample's ELF is refused")
	code = c.close()
	mcp.check(code == 0, "the server ends when stdin does", "exit %s" % code)


def main():
	p = argparse.ArgumentParser(description="#291: the MCP resolves symbols and lines through the ELF.")
	p.add_argument("headless")
	p.add_argument("gcc")
	p.add_argument("objcopy")
	p.add_argument("nm")
	p.add_argument("gdb")
	p.add_argument("work")
	p.add_argument("--bios")
	p.add_argument("--sample")
	p.add_argument("--disc", help="#303: the sample's disc (.cue), loaded with --sample's ELF given")
	p.add_argument("--other", help="another sample's ELF, refused with the program loaded")
	options = p.parse_args()
	if (options.bios is None) != (options.sample is None):
		print("FAIL --bios and --sample go together")
		return 1
	if (options.disc or options.other) and not options.sample:
		print("FAIL --disc and --other go with --sample")
		return 1
	try:
		run(options)
	except mcp.Failure as f:
		print("FAIL " + str(f))
		return 1
	print("PASS")
	return 0


if __name__ == "__main__":
	sys.exit(main())
