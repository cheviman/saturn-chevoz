"""
 *    Name:         log.py
 *    Description:  The run's one log (#92): a boot ROM written here sends "hi from sci" over the master's SCI (SH7604
 *                  manual, 13.2 and table 13.3: 9600 bit/s 8N1), and the same line comes out of chevoz_headless --log's
 *                  stderr, of the MCP's log and of Saturn Explorer's log block. Controls: a run without --log prints
 *                  no line, and the run with it gives the frame hashes of the run without.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
"""

import os
import re
import struct
import subprocess
import sys

import mcp
import se_live

# Lines as sdk/tests/log sends them (cheviman/saturn-fullset#26: libjanus's "level: text"), with what a face could
# change on the way: quotes, backslashes, a percent sign, a tab, UTF-8 and a line of the 127 bytes a log line may take.
LINES = ["error: first error, level 1", 'warn: "quotes" \\ back\\slash, 100% %s %n', "info: a\ttab and caf\u00e9",
	"debug: " + "0123456789" * 12]
TEXT = ("\n".join(LINES) + "\n").encode("utf-8")
FRAMES = 24          # 9600 bit/s 8N1 sends 16 bytes a frame


def sci_rom():
	"""Sets the SCI's BRR and TE, then each character into TDR once TDRE is 1, TDRE cleared; then loops."""
	code = [0xD10A,          # MOV.L lit,R1: the SCI's registers
		0xE016, 0x8011,      # BRR = 22
		0xE020, 0x8012,      # SCR = TE
		0xD209,              # MOV.L lit,R2: the text
		0x6324,              # loop: MOV.B @R2+,R3
		0x2338, 0x8909,      # TST R3,R3; BT done
		0x8414, 0xC880, 0x89FC,      # wait: SSR's TDRE
		0x6033, 0x8013,      # TDR = R3
		0x8414, 0xC97F, 0x8014,      # TDRE cleared
		0xAFF3, 0x0009,      # BRA loop
		0xAFFE, 0x0009]      # done: BRA itself
	rom = bytearray(mcp.ROM_BYTES)
	struct.pack_into(">II", rom, 0, 0x100, mcp.RESET_SP)
	for i, word in enumerate(code):
		struct.pack_into(">H", rom, 0x100 + 2 * i, word)
	struct.pack_into(">II", rom, 0x12C, 0xFFFFFE00, 0x140)
	rom[0x140:0x140 + len(TEXT) + 1] = TEXT + b"\0"
	return bytes(rom)


def taps_rom():
	"""One write where no device is (05000000 on the bus) and the CD block's Get Status (CR1-CR4 0, the fourth write
	sends it); then loops."""
	writes = [(0x25000000, 0), (0x25890018, 0), (0x2589001C, 0), (0x25890020, 0), (0x25890024, 0)]
	code, literals = [], []
	for address, value in writes:
		code += [None, 0xE000 | value, 0x2101]      # MOV.L lit,R1; MOV #value,R0; MOV.W R0,@R1
		literals.append((len(code) - 3, address))
	code += [0xAFFE, 0x0009]
	rom = bytearray(mcp.ROM_BYTES)
	struct.pack_into(">II", rom, 0, 0x100, mcp.RESET_SP)
	pool = 0x100 + (2 * len(code) + 3 & ~3)
	for n, (at, address) in enumerate(literals):
		pc = 0x100 + 2 * at
		code[at] = 0xD100 | (pool + 4 * n - ((pc + 4) & ~3)) // 4
		struct.pack_into(">I", rom, pool + 4 * n, address)
	for i, word in enumerate(code):
		struct.pack_into(">H", rom, 0x100 + 2 * i, word)
	return bytes(rom)


def taps(headless, work, disc):
	"""The sources that are off until asked for (debug/log_taps.h): the same lines on stderr and through the MCP."""
	bios = os.path.join(work, "taps-rom.bin")
	with open(bios, "wb") as f:
		f.write(taps_rom())
	names = ["mmio", "cdblock", "loader"]

	def run(name, options):
		hashes = os.path.join(work, name + ".txt")
		done = subprocess.run([headless, disc, str(FRAMES), bios, "--frame-hashes", hashes] + options, capture_output=True, check=True)
		lines = [l for l in done.stderr.decode("utf-8", "replace").splitlines() if l.split(" ")[0] in names]
		with open(hashes, "rb") as f:
			return lines, f.read()

	on, with_taps = run("taps-on", [o for n in names for o in ("--log-source", n)])
	off, without = run("taps-off", [])
	mcp.check(not off, "control: without --log-source none of its lines", str(off))
	mcp.check(with_taps == without, "and the frames' hashes are the same with the three on")
	mcp.check(any(re.fullmatch(r"mmio f=\d+: write of 2 bytes at [0-9A-F]{8}, not implemented \(the first time\)", l) for l in on),
		"the radar says the write no device takes", str(on))
	mcp.check(any(re.fullmatch(r"cdblock f=\d+: command CR1-CR4 0000 0000 0000 0000", l) for l in on), "the CD block's command is said", str(on))
	mcp.check(any(l.startswith("loader f=0: BIOS ") for l in on) and any(l.startswith("loader f=0: disc mounted: ") for l in on),
		"the loader says the BIOS and the disc", str(on))

	client = mcp.Client(headless, os.path.join(work, "mcp-taps.log"))
	client.request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "log", "version": "1"}})
	for name in names:
		client.data("log", {"tap": name, "on": True})
	client.data("load", {"bios": bios, "disc": disc})
	client.data("run", {"frames": FRAMES})
	answer = client.data("log")
	said = [l["text"] for l in answer["lines"] if l["source"] in names]
	mcp.check(sorted(said) == sorted(on), "the MCP's log has the headless's lines, each with its source", str(said) + " / " + str(on))
	client.process.stdin.close()
	client.process.wait(timeout=60)


def plain(headless, work, disc, bios, name, options):
	hashes = os.path.join(work, name + ".txt")
	done = subprocess.run([headless, disc, str(FRAMES), bios, "--frame-hashes", hashes] + options, capture_output=True, check=True)
	lines = [line for line in done.stderr.replace(b"\r\n", b"\n").split(b"\n") if line.startswith(b"sci ")]
	with open(hashes, "rb") as f:
		return lines, f.read()


def main():
	headless, work = sys.argv[1], os.path.abspath(sys.argv[2])
	os.makedirs(work, exist_ok=True)
	bios = os.path.join(work, "sci-rom.bin")
	with open(bios, "wb") as f:
		f.write(sci_rom())
	disc = os.path.join(work, "empty.cd")
	mcp.disc_folder(disc)

	logged, with_log = plain(headless, work, disc, bios, "logged", ["--log"])
	silent, without = plain(headless, work, disc, bios, "silent", [])
	texts = [re.fullmatch(rb"sci master f=\d+: (.*)", l, re.DOTALL) for l in logged]
	mcp.check(len(logged) == len(LINES) and all(texts) and [m.group(1) for m in texts] == [l.encode("utf-8") for l in LINES],
		"--log prints the program's lines on stderr, from the master, byte for byte", str(logged))
	wanted = [l.decode("utf-8") for l in logged]
	mcp.check(not silent, "control: without --log, no line", str(silent))
	mcp.check(with_log == without, "and the frames' hashes are the same with it and without")
	only, _ = plain(headless, work, disc, bios, "slave", ["--log", "--log-chip", "slave"])
	mcp.check(not only, "--log-chip slave prints none of the master's", str(only))
	last = int(re.match(rb"sci master f=(\d+)", logged[-1]).group(1))
	only, _ = plain(headless, work, disc, bios, "last", ["--log", "--log-chip", "master", "--log-frames", "%d-%d" % (last, last)])
	mcp.check(only == logged[-1:], "--log-frames prints those of its frames", str(only))

	client = mcp.Client(headless, os.path.join(work, "mcp.log"))
	client.request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "log", "version": "1"}})
	client.data("load", {"bios": bios, "disc": disc})
	client.data("run", {"frames": FRAMES})
	answer = client.data("log")
	sci = [l for l in answer["lines"] if l["source"] == "sci master"]
	mcp.check([l["text"] for l in sci] == wanted and all(l["level"] == "info" and l["text"].startswith("sci master f=%d:" % l["frame"]) for l in sci),
		"the MCP's log has the same lines, with their source, level and frame", str(answer))
	mcp.check(client.data("log", {"after": answer["last"]})["lines"] == [], "read on from the last line: nothing new")
	mcp.check(client.data("log", {"source": "sci slave"})["lines"] == [], "control: the slave sent nothing")
	of = lambda args: [l["text"] for l in client.data("log", args)["lines"]]
	mcp.check(of({"chip": "master"}) == wanted and of({"chip": "slave"}) == [] and of({"chip": "VDP2"}) == [],
		"by chip: the lines that name it", str(of({"chip": "master"})))
	last = sci[-1]["frame"]
	mcp.check(of({"from_frame": last}) == wanted[-1:] and of({"to_frame": last - 1}) == wanted[:-1] and of({"from_frame": last + 1}) == [],
		"by frame: from and to", str(of({"from_frame": last})))
	client.process.stdin.close()
	client.process.wait(timeout=60)

	process, where, _, log = se_live.start(headless, work, "se", bios, disc, FRAMES, True)
	live = se_live.Live(where)
	seen = list(live.request("GET")["log"])
	for _ in range(FRAMES - 1):
		live.request("STP", 1)
		seen += live.request("GET")["log"]
	live.request("RUN")
	try:
		while True:
			seen += live.request("GET")["log"]
	except (EOFError, OSError):
		pass
	live.close()
	se_live.finish(process, log, "se", work)
	# The protocol's log block holds 96 bytes a line, NUL-ended: a longer one is cut there.
	cut = [l.encode("utf-8")[:se_live.LOG_LINE_BYTES - 1].decode("utf-8", "replace") for l in wanted]
	mcp.check([l for l in seen if l.startswith("sci ")] == cut, "Saturn Explorer's log block carries the same lines once, to its 95 bytes", str(seen))
	taps(headless, work, disc)
	print("log: all checks passed")
	return 0


if __name__ == "__main__":
	try:
		sys.exit(main())
	except mcp.Failure as e:
		print("FAIL " + str(e))
		sys.exit(1)
