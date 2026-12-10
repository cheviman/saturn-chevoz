"""
 *    Name:         mcp.py
 *    Description:  chevoz_headless --mcp driven the way an MCP client drives it (#11): initialize, tools/list,
 *                  tools/call; a game is loaded, paused, its RAM read and a screenshot taken. What the tools answer
 *                  is compared with what the command line writes for the same frame: --dump's memories, --trace's
 *                  work RAM and --png's frame. Reading and shooting change nothing: the run goes on and a later
 *                  frame still matches the command line's. Without --bios and --disc, the program under test is a
 *                  boot ROM written here that counts in a loop, writing the count to each memory and to the back
 *                  screen's colour. --control: a byte written, and a frame more, must be found apart.
 *                  propose_issue writes its folder, whose evidence is compared with the same reference; its filing runs
 *                  against a stand-in for gh given by path (Python on a script named "issue"), never GitHub's.
 *    Version:      0.1.0
 *    Created:      04-12-2026
 *    Modified:     09-12-2026
 *    Author:       Sebastian Toyos
"""

import argparse
import base64
import json
import os
import queue
import shutil
import struct
import subprocess
import sys
import threading
import time

# How long a message may take to be answered: a long run of a real game on a loaded machine.
ANSWER_SECONDS = 600
READ_CHUNK = 65536                   # read_memory's largest read
CACHE_THROUGH = 0x20000000           # SH7604 manual, table 7.3
WRAM_LOW, WRAM_HIGH, WRAM_BYTES = 0x00200000, 0x06000000, 0x100000
# --dump's files and where the bus has each (SCU User's Manual, Figure 1.3, p. 4).
DUMPED = [("vdp1-vram.bin", 0x05C00000), ("vdp2-vram.bin", 0x05E00000), ("cram.bin", 0x05F00000),
	("sound-ram.bin", 0x05A00000), ("vdp2-regs.bin", 0x05F80000), ("backup.bin", 0x00180000)]
TOOLS = {"load", "status", "run", "step", "resume", "pause", "memory_map", "read_memory", "write_memory",
	"registers", "screenshot", "propose_issue"}
# The stand-in for gh: "<python> issue create ..." runs this script, which records what it was given.
FAKE_GH = """import json, sys
args = sys.argv[1:]
with open(args[args.index("--body-file") + 1], "rb") as f:
	body = f.read().decode("utf-8")
with open("gh-called.json", "w", encoding="utf-8") as f:
	json.dump({"args": args, "body": body}, f)
if "refuse this" in args[args.index("--title") + 1]:
	print("stand-in: refused")
	sys.exit(3)
print("https://github.com/owner/name/issues/1")
"""
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"

# The synthetic boot ROM: 512 KB, the reset PC and SP in vectors 0 and 1 (SH7604 manual, table 4.4).
ROM_BYTES = 0x80000
CODE_AT = 0x100
RESET_SP = 0x06100000


def boot_rom():
	"""TVMD gets DISP on; then a loop counts in R0 and stores the count (SH7604 manual, tables 2.12-2.16)."""
	# Registers loaded once: R1 TVMD, R7 its value, then the loop's targets, cache-through.
	loads = [(1, 0x25F80000), (7, 0x00008000),
		(2, 0x26000000),    # work RAM high
		(3, 0x25E00100),    # VDP2 VRAM
		(4, 0x25E00000),    # VDP2 VRAM word 0: the back screen's colour (BKTA 0 at reset)
		(5, 0x25A00100),    # sound RAM
		(6, 0x25F00010),    # color RAM
		(8, 0x20200000)]    # work RAM low
	code = [None] * len(loads)
	code.append(0x2001 | 1 << 8 | 7 << 4)                       # MOV.W R7,@R1
	loop = len(code)
	code.append(0x7000 | 0 << 8 | 1)                            # ADD #1,R0
	for opcode, n in ((0x2002, 2), (0x2002, 3), (0x2001, 4), (0x2002, 5), (0x2001, 6), (0x2002, 8)):
		code.append(opcode | n << 8 | 0 << 4)                   # MOV.L / MOV.W R0,@Rn
	branch = len(code)
	code.append(0xA000 | ((loop - branch - 2) & 0xFFF))         # BRA loop: PC + 4 + disp * 2
	code.append(0x0009)                                         # NOP, its delay slot
	rom = bytearray(ROM_BYTES)
	struct.pack_into(">II", rom, 0, CODE_AT, RESET_SP)
	pool = (CODE_AT + 2 * len(code) + 3) & ~3
	for i, (n, value) in enumerate(loads):
		literal = pool + 4 * i
		at = CODE_AT + 2 * i
		code[i] = 0xD000 | n << 8 | (literal - ((at & ~3) + 4)) // 4    # MOV.L @(disp,PC),Rn
		struct.pack_into(">I", rom, literal, value)
	for i, word in enumerate(code):
		struct.pack_into(">H", rom, CODE_AT + 2 * i, word)
	return bytes(rom)


def disc_folder(path):
	"""A disc folder (#70) with nothing to run: the boot ROM above never reads the disc."""
	os.makedirs(path, exist_ok=True)
	ip = bytearray(0x8000)
	ip[0:0x100] = b" " * 0x100
	ip[0:16] = b"SEGA SEGASATURN "
	ip[0x20:0x2A] = b"T-TEST-MCP"
	with open(os.path.join(path, "IP.BIN"), "wb") as f:
		f.write(ip)
	# A.BIN, the file the BIOS would boot, and the three files the primary volume names (satdisc_iso.c).
	for name in ("A.BIN", "ABS.TXT", "BIB.TXT", "CPY.TXT"):
		with open(os.path.join(path, name), "wb") as f:
			f.write(b"\x00\x09\x00\x09")


class Failure(Exception):
	pass


def check(condition, what, detail=""):
	if not condition:
		raise Failure(what + (": " + detail if detail else ""))
	print("ok " + what)


class Client:
	"""An MCP client over stdio: one JSON message per line."""

	def __init__(self, headless, log, options=(), cwd=None):
		self.log = open(log, "wb")
		self.process = subprocess.Popen([headless, "--mcp"] + list(options), stdin=subprocess.PIPE, stdout=subprocess.PIPE,
			stderr=self.log, cwd=cwd)
		self.lines = queue.Queue()
		self.id = 0
		threading.Thread(target=self.read, daemon=True).start()

	def read(self):
		for line in self.process.stdout:
			self.lines.put(line)
		self.lines.put(None)

	def send_line(self, text):
		self.process.stdin.write(text.encode("utf-8") + b"\n")
		self.process.stdin.flush()

	def answer(self):
		try:
			line = self.lines.get(timeout=ANSWER_SECONDS)
		except queue.Empty:
			raise Failure("no answer in %d s" % ANSWER_SECONDS)
		if line is None:
			raise Failure("the server closed stdout")
		try:
			return json.loads(line.decode("utf-8"))
		except ValueError:
			raise Failure("stdout carries a line that is not JSON: %r" % line[:200])

	def request(self, method, params=None):
		self.id += 1
		message = {"jsonrpc": "2.0", "id": self.id, "method": method}
		if params is not None:
			message["params"] = params
		self.send_line(json.dumps(message))
		reply = self.answer()
		if reply.get("id") != self.id:
			raise Failure("%s: the answer is not to this request: %s" % (method, json.dumps(reply)[:200]))
		return reply

	def tool(self, name, arguments=None, fails=False):
		result = self.request("tools/call", {"name": name, "arguments": arguments or {}}).get("result")
		if result is None or bool(result.get("isError")) != fails:
			raise Failure("%s %s: %s" % (name, "should fail" if fails else "failed", json.dumps(result)[:300]))
		return result

	def data(self, name, arguments=None):
		return json.loads(self.tool(name, arguments)["content"][0]["text"])

	def read_memory(self, address, length):
		out = bytearray()
		while len(out) < length:
			n = min(READ_CHUNK, length - len(out))
			out += bytes.fromhex(self.data("read_memory", {"address": "%08X" % (address + len(out)), "length": n})["hex"])
		return bytes(out)

	def screenshot(self, path):
		# The tool only writes new files: the last run's goes first.
		if os.path.exists(path):
			os.remove(path)
		content = self.tool("screenshot", {"file": path})["content"]
		if content[0]["type"] != "image" or content[0]["mimeType"] != "image/png":
			raise Failure("screenshot: no image content")
		return base64.b64decode(content[0]["data"], validate=True)

	def close(self):
		self.process.stdin.close()
		code = self.process.wait(timeout=60)
		self.log.close()
		return code


def contents(path):
	with open(path, "rb") as f:
		return f.read()


def reference(headless, disc, bios, frames, folder):
	"""What the command line gives after `frames` frames: --dump's files, --png's frame, --trace's work RAM."""
	shutil.rmtree(folder, ignore_errors=True)
	os.makedirs(folder)
	dump = os.path.join(folder, "dump")
	png = os.path.join(folder, "frame.png")
	for arguments in (["--dump", dump, "--png", png], ["--trace", str(frames - 1)]):
		with open(os.path.join(folder, "headless.log"), "ab") as log:
			subprocess.run([headless, disc, str(frames), bios] + arguments, cwd=folder, stdout=log, stderr=log, check=True)
	memories = [(name, address, contents(os.path.join(dump, name))) for name, address in DUMPED]
	for name, address in (("wl", WRAM_LOW), ("wh", WRAM_HIGH)):
		data = contents(os.path.join(folder, "%s_cpp_%d.bin" % (name, frames - 1)))
		check(len(data) == WRAM_BYTES, "--trace wrote %s of frame %d" % (name, frames))
		memories.append((name, address, data))
	return memories, contents(png)


# VDP2's registers computed at the read (ST-058-R2: TVSTAT 180004H, HCNT 180008H, VCNT 18000AH): read_memory gives
# what a program reads (#449), --dump the store. peek.cpp compares them with the program's own read.
COMPUTED = {"vdp2-regs.bin": [(0x004, 2), (0x008, 4)]}


def without_computed(name, data):
	out = bytearray(data)
	for at, size in COMPUTED.get(name, ()):
		out[at:at + size] = bytes(size)
	return bytes(out)


def differences(client, memories):
	"""The memories whose bytes read through MCP are not the reference's, with the first offset apart."""
	apart = []
	for name, address, expected in memories:
		got = without_computed(name, client.read_memory(address, len(expected)))
		expected = without_computed(name, expected)
		if got != expected:
			first = next(i for i in range(len(expected)) if got[i] != expected[i])
			apart.append("%s at +%X" % (name, first))
	return apart


def proposal(title, dump=(), **more):
	arguments = {"title": title, "milestone": "Emulator", "needed": "a read of X", "where": "mcp.py, frame under test",
		"done_when": "X reads as the console reads it", "dump": [{"address": "%08X" % a, "length": n} for a, n in dump]}
	arguments.update(more)
	return arguments


def folders(path):
	return sorted(os.listdir(path)) if os.path.isdir(path) else []


def check_proposal(client, into, memories, png, synthetic):
	"""propose_issue at the frame under test: its evidence against the command line's bytes of that frame."""
	high = memories[-1][2]
	result = client.data("propose_issue", proposal("No read of X!", [(WRAM_HIGH, 64), (WRAM_HIGH + 0x800, 600)]))
	folder = result["folder"]
	check(result["filed"] is False and os.path.basename(folder) == "no-read-of-x" and
		sorted(result["files"]) == sorted(os.listdir(folder)), "a proposal is a new folder named after its title",
		json.dumps(result))
	check(contents(os.path.join(folder, "dump-06000000-64.bin")) == high[:64] and
		contents(os.path.join(folder, "dump-06000800-600.bin")) == high[0x800:0x800 + 600], "its dumps are --trace's bytes of the frame")
	check(contents(os.path.join(folder, "screenshot.png")) == png, "its screenshot is --png's file")
	registers = client.data("registers")
	text = contents(os.path.join(folder, "registers.txt")).decode("utf-8")
	check("PC=" + registers["master"]["pc"] in text and "R15=" + registers["slave"]["r"][15] in text, "its registers are both SH-2s'")
	trace = contents(os.path.join(folder, "trace.txt")).decode("utf-8").splitlines()
	master = trace[0].split()
	check(master[0] == "master:" and len(master) == 17 and trace[1].startswith("slave:"), "its trace is 16 PCs of each CPU", str(trace))
	if synthetic:
		check(all(CODE_AT <= int(pc, 16) < 2 * CODE_AT for pc in master[1:]), "the master's PCs are the counting loop's", trace[0])
	body = contents(os.path.join(folder, "body.md")).decode("utf-8")
	first = "06000000  " + " ".join("%02x" % b for b in high[:16])
	for part in ("## What was needed\n\na read of X", "## Where it came up\n\nmcp.py", "## Done when\n\nX reads as",
			"## Evidence", first, "the first 256", "screenshot.png", trace[0]):
		check(part in body, "the body has %r" % part[:40], body[:400])
	summary = json.loads(contents(os.path.join(folder, "proposal.json")))
	check(summary["title"] == "No read of X!" and summary["milestone"] == "Emulator", "proposal.json")
	again = client.data("propose_issue", proposal("No read of X!"))["folder"]
	check(os.path.basename(again) == "no-read-of-x-2", "the same title again takes another folder", again)
	check(contents(os.path.join(folder, "body.md")).decode("utf-8") == body, "and leaves the first as it was")

	taken = folders(into)
	client.tool("propose_issue", proposal("  "), fails=True)
	client.tool("propose_issue", proposal("two\nlines"), fails=True)
	client.tool("propose_issue", proposal("bad dump", [(0x40000000, 4)]), fails=True)
	client.tool("propose_issue", proposal("long dump", [(WRAM_HIGH, 65537)]), fails=True)
	client.tool("propose_issue", {"title": "no fields"}, fails=True)
	check(folders(into) == taken, "a refused proposal writes nothing")
	off = client.tool("propose_issue", proposal("file it", file=True), fails=True)["content"][0]["text"]
	check(folders(into) == sorted(taken + ["file-it"]) and "filing is off" in off and "file-it" in off,
		"without --gh nothing is filed: the reason, and the proposal in its folder", off)


def check_filing(headless, work, bios, disc):
	"""The filing path against the stand-in gh: what it is given, and what a failure of it answers."""
	where = os.path.join(work, "gh")
	shutil.rmtree(where, ignore_errors=True)
	os.makedirs(where)
	with open(os.path.join(where, "issue"), "w", encoding="utf-8") as f:
		f.write(FAKE_GH)
	client = Client(headless, os.path.join(work, "mcp-gh.log"),
		["--proposals", "out", "--gh", sys.executable, "--gh-repo", "owner/name"], where)
	try:
		client.data("load", {"bios": bios, "disc": disc})
		client.data("run", {"frames": 2})
		# What a shell or a careless quoting would change.
		title = 'A "quoted" gap & %PATH% $(echo) \\ \u00f1\u2192 ends in \\'
		result = client.data("propose_issue", proposal(title, [(WRAM_HIGH, 16)], file=True))
		check(result["filed"] is True and result["issue"] == "https://github.com/owner/name/issues/1", "filed through the stand-in", json.dumps(result))
		called = json.loads(contents(os.path.join(where, "gh-called.json")))
		args = called["args"]
		check(args[:3] == ["create", "--repo", "owner/name"] and args[args.index("--title") + 1] == title and
			args[args.index("--milestone") + 1] == "Emulator", "its arguments arrive as written", json.dumps(args))
		body = contents(os.path.join(where, result["folder"], "body.md")).decode("utf-8")
		check(called["body"] == body and "## Done when" in body, "and the body is the folder's body.md")
		refused = client.tool("propose_issue", proposal("refuse this", file=True), fails=True)["content"][0]["text"]
		check("(3)" in refused and "stand-in: refused" in refused and "refuse-this" in refused,
			"a failing gh is an error that says why and where the proposal is", refused)
		os.remove(os.path.join(where, "gh-called.json"))
		check(client.data("propose_issue", proposal("only written"))["filed"] is False and
			not os.path.exists(os.path.join(where, "gh-called.json")), "without file, gh is not run")
	finally:
		client.close()
	check_name_refused(headless, work, where)
	if sys.platform == "win32":
		check_batch_refused(headless, work, where)


def check_name_refused(headless, work, where):
	"""A bare name would be looked for in the current folder and in PATH, where another program of that name may be:
	--gh takes a full path. The name here is this Python's, so a server that looked for it would run the stand-in."""
	client = Client(headless, os.path.join(work, "mcp-name.log"),
		["--proposals", "out", "--gh", os.path.basename(sys.executable), "--gh-repo", "owner/name"], where)
	try:
		answer = client.request("tools/call", {"name": "propose_issue", "arguments": proposal("by name", file=True)})["result"]
		text = answer["content"][0]["text"]
		check(answer["isError"] and "full path" in text and "by-name" in text and
			not os.path.exists(os.path.join(where, "gh-called.json")), "a program given by name is not looked for", text[:300])
	finally:
		client.close()


def check_batch_refused(headless, work, where):
	"""Windows runs a .bat or .cmd through cmd.exe, which would run what a title says: such a gh is never run."""
	shim = os.path.join(where, "shim.cmd")
	with open(shim, "w", encoding="ascii", newline="\r\n") as f:
		f.write("@echo off\necho ran> shim-ran.txt\n")
	client = Client(headless, os.path.join(work, "mcp-batch.log"),
		["--proposals", "out", "--gh", shim, "--gh-repo", "owner/name"], where)
	try:
		answer = client.request("tools/call", {"name": "propose_issue",
			"arguments": proposal('x" & echo y> injected.txt & "', file=True)})["result"]
		ran = [name for name in ("shim-ran.txt", "injected.txt") if os.path.exists(os.path.join(where, name))]
		check(answer["isError"] and "batch file" in answer["content"][0]["text"] and not ran,
			"a batch file as gh is refused and nothing of it runs", "%s %s" % (ran, answer["content"][0]["text"][:200]))
	finally:
		client.close()


def run(options):
	headless = os.path.abspath(options.headless)
	work = os.path.abspath(options.work)
	os.makedirs(work, exist_ok=True)
	synthetic = options.bios is None
	if synthetic:
		bios = os.path.join(work, "count-rom.bin")
		with open(bios, "wb") as f:
			f.write(boot_rom())
		disc = os.path.join(work, "empty.cd")
		disc_folder(disc)
	else:
		bios, disc = os.path.abspath(options.bios), os.path.abspath(options.disc)
	frames = options.frames
	memories, png = reference(headless, disc, bios, frames, os.path.join(work, "at-%d" % frames))

	proposals = os.path.join(work, "proposals")
	shutil.rmtree(proposals, ignore_errors=True)
	client = Client(headless, os.path.join(work, "mcp.log"), ["--proposals", proposals])
	try:
		hello = client.request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
			"clientInfo": {"name": "mcp.py", "version": "0.1.0"}})["result"]
		check(hello["protocolVersion"] == "2025-06-18" and "tools" in hello["capabilities"], "initialize")
		client.send_line(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}))
		check(client.request("ping")["result"] == {}, "ping, and the notification got no answer")
		listed = client.request("tools/list")["result"]["tools"]
		check(TOOLS <= {t["name"] for t in listed}, "tools/list names every tool")
		check(all(t["inputSchema"]["type"] == "object" and t["description"] for t in listed), "every tool has its schema")
		check(client.request("no/such")["error"]["code"] == -32601, "unknown method")
		client.send_line("this is not JSON")
		broken = client.answer()
		check(broken["id"] is None and broken["error"]["code"] == -32700, "a line that is not JSON")
		check(client.request("tools/call", {"name": "no_such"})["error"]["code"] == -32602, "unknown tool")
		check(client.data("status")["loaded"] is False, "nothing loaded at the start")
		client.tool("read_memory", {"address": "06000000", "length": 4}, fails=True)
		client.tool("run", {"frames": 1}, fails=True)
		check(True, "reading and running before a load are errors")

		state = client.data("load", {"bios": bios, "disc": disc})
		check(state["loaded"] and state["paused"] and state["frame"] == 0, "a game is loaded, paused", json.dumps(state))
		client.data("run", {"frames": frames - 1})
		state = client.data("step")
		check(state["paused"] and state["frame"] == frames, "run and step to frame %d" % frames, json.dumps(state))

		if options.control:
			before = client.data("propose_issue", proposal("control", [(WRAM_HIGH + 0x800, 16)]))["folder"]
			client.data("write_memory", {"address": "06000800", "hex": "5a"})
			after = client.data("propose_issue", proposal("control", [(WRAM_HIGH + 0x800, 16)]))["folder"]
			check(contents(os.path.join(before, "dump-06000800-16.bin")) != contents(os.path.join(after, "dump-06000800-16.bin")),
				"control: a proposal's dump is the memory as it stands")
			apart = differences(client, memories)
			check(any(a.startswith("wh ") for a in apart), "control: a written byte is found", str(apart))
			if synthetic:
				client.data("run", {"frames": 1})
				apart = differences(client, memories)
				check(any(a.startswith("vdp2-vram.bin") for a in apart), "control: a frame more is found in VDP2 VRAM", str(apart))
				check(client.screenshot(os.path.join(work, "mcp.png")) != png, "control: and in the screenshot")
			print("control: the comparisons failed as they must")
			return

		apart = differences(client, memories)
		check(not apart, "every memory read at frame %d is --dump's and --trace's" % frames, ", ".join(apart))
		high = memories[-1][2]
		check(client.read_memory(WRAM_HIGH + CACHE_THROUGH, READ_CHUNK) == high[:READ_CHUNK], "the cache-through address reads the same")
		shot_path = os.path.join(work, "mcp.png")
		shot = client.screenshot(shot_path)
		check(shot.startswith(PNG_SIGNATURE) and shot == contents(shot_path), "screenshot, as image content and as a file")
		check(shot == png, "the screenshot is --png's file, byte for byte")
		registers = client.data("registers")
		check(len(registers["master"]["r"]) == 16 and len(registers["slave"]["pc"]) == 8, "both SH-2s' registers")
		if synthetic:
			check(CODE_AT <= int(registers["master"]["pc"], 16) < 2 * CODE_AT and int(registers["master"]["r"][0], 16) > 0,
				"the master is in the counting loop", json.dumps(registers["master"]))
		check(client.data("memory_map")["regions"], "memory_map")
		check_proposal(client, proposals, memories, png, synthetic)

		# Observing changed nothing: the same session goes on and still gives the command line's later frame.
		later, later_png = reference(headless, disc, bios, 2 * frames, os.path.join(work, "at-%d" % (2 * frames)))
		check(client.data("run", {"frames": frames})["frame"] == 2 * frames, "run on to frame %d" % (2 * frames))
		apart = differences(client, later)
		check(not apart, "after all those reads, frame %d is still the command line's" % (2 * frames), ", ".join(apart))
		check(client.screenshot(shot_path) == later_png, "and its screenshot")
		if synthetic:
			check(later_png != png, "the two frames differ, so the comparisons can tell them apart")

		check(client.data("resume")["paused"] is False, "resume")
		before = client.data("status")["frame"]
		time.sleep(0.5)
		check(client.data("status")["frame"] > before, "resumed, it runs on its own while it answers")
		client.tool("step", fails=True)
		stopped = client.data("pause")["frame"]
		time.sleep(0.2)
		check(client.data("status")["frame"] == stopped, "paused, it stays at its frame")

		check(client.data("write_memory", {"address": "06000800", "hex": "DEADbeef"})["writes"] == 1, "write_memory")
		check(client.data("read_memory", {"address": "0x26000800", "length": 4})["hex"] == "deadbeef", "and read back")
		client.tool("write_memory", {"address": "00000000", "hex": "00"}, fails=True)
		# The SH-2's own on-chip modules (#449): FRT's TIER is H'01 at reset (SH7604 manual, 11.2.4); the purge area
		# has nothing to read.
		check(client.data("read_memory", {"address": "FFFFFE10", "length": 1, "cpu": "slave"})["hex"] == "01",
			"the slave's own TIER is read")
		client.tool("read_memory", {"address": "FFFFFE10", "length": 1, "cpu": "both"}, fails=True)
		client.tool("read_memory", {"address": "40000000", "length": 1}, fails=True)
		client.tool("read_memory", {"address": "06000000", "length": 0}, fails=True)
		client.tool("run", {"frames": 1.5}, fails=True)
		client.tool("load", {"bios": os.path.join(work, "no-such-bios")}, fails=True)
		check(True, "the BIOS written, the purge area, a bad cpu, a bad length, half a frame and a missing BIOS are errors")

		# A client's paths: a shot replaces no file and writes nothing but a .png, and only a 512 KB file is a BIOS.
		taken = contents(shot_path)
		client.tool("screenshot", {"file": shot_path}, fails=True)
		check(contents(shot_path) == taken, "a screenshot over a file there is refused, the file as it was")
		other = os.path.join(work, "shot.txt")
		client.tool("screenshot", {"file": other}, fails=True)
		check(not os.path.exists(other), "a screenshot into a file not .png is refused, nothing written")
		small = os.path.join(work, "not-a-bios")
		with open(small, "wb") as f:
			f.write(b"a file that is not a BIOS")
		client.tool("load", {"bios": small}, fails=True)
		check(True, "a file that is not 512 KB is not loaded as a BIOS")
	finally:
		code = client.close()
	check(code == 0, "the server ends when stdin does", "exit %d" % code)
	check_filing(headless, work, bios, disc)


def main():
	parser = argparse.ArgumentParser()
	parser.add_argument("headless")
	parser.add_argument("work")
	parser.add_argument("--bios")
	parser.add_argument("--disc")
	parser.add_argument("--frames", type=int, default=120)
	parser.add_argument("--control", action="store_true")
	options = parser.parse_args()
	if (options.bios is None) != (options.disc is None):
		parser.error("--bios and --disc go together")
	try:
		run(options)
	except Failure as failure:
		print("FAIL " + str(failure))
		return 1
	print("PASS")
	return 0


if __name__ == "__main__":
	sys.exit(main())
