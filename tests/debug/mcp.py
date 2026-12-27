"""
 *    Name:         mcp.py
 *    Description:  chevoz_headless --mcp driven the way an MCP client drives it (#7): initialize, tools/list,
 *                  tools/call; a game is loaded, paused, its RAM read and a screenshot taken. What the tools answer
 *                  is compared with what the command line writes for the same frame: --dump's memories, --trace's
 *                  work RAM and --png's frame. Reading and shooting change nothing: the run goes on and a later
 *                  frame still matches the command line's. Without --bios and --disc, the program under test is a
 *                  boot ROM written here that counts in a loop, writing the count to each memory and to the back
 *                  screen's colour. --control: a byte written, and a frame more, must be found apart.
 *                  propose_issue writes its folder, whose evidence is compared with the same reference; its filing runs
 *                  against a stand-in for gh given by path (Python on a script named "issue"), never GitHub's.
 *                  #164: the boot ROM starts the slave, the 68000 and the SCU DSP too; each is stepped, breakpoints and
 *                  watchpoints are set that never hit, a state is saved, and the run ends in the plain run's state, byte
 *                  for byte. Then each call's control: breakpoints and watchpoints where the program runs and stores,
 *                  registers written, input set, a state loaded. --control: a register written is found in the state.
 *                  #262: the video viewers are refused inside a held frame and called between two, and the run still
 *                  ends in the plain run's state.
 *                  #264: a second boot ROM's slave is stopped in jobs its doorbell starts, inside the master's write.
 *                  #328: load's dsp_ring_notices and the command line's --dsp-ring-notices give the same one notice of a
 *                  boot ROM that fills sound RAM under the SCSP's DSP, and none once MPRO is cleared first.
 *    Version:      0.3.1
 *    Created:      04-12-2026
 *    Modified:     27-12-2026 (#355: assemble takes bra and bsr), 26-12-2026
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
	"registers", "screenshot", "propose_issue", "vdp1_list", "vdp1_dots", "vdp2_screens", "vdp2_cycles", "vram_map"}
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
# #164: the reset vector goes to SETUP_AT, which starts the SCU DSP, the 68000 and the slave and then runs the counting
# loop at CODE_AT. Both SH-2s take the reset vector: the slave finds the flag the master set before SSHON and goes to
# its own loop at SLAVE_AT.
SETUP_AT = 0x400
SLAVE_AT = 0x600
SLAVE_FLAG = 0x20280000              # work RAM low, cache-through: zero at power on, 1 once the master issued SSHON
SLAVE_COUNT = 0x26080000             # work RAM high, where the slave stores its count
SMPC_COMREG, SMPC_SF = 0x2010001F, 0x20100063    # ST-169-R1, Table 2.1 (system_bus.h's SMPC_COMREG_AT, SMPC_SF_AT)
SMPC_SSHON, SMPC_SNDON = 0x02, 0x06              # ST-169-R1, Tables 2.1-2.3, p. 12
SOUND_RAM = 0x25A00000               # the 68000's address 0 (SCU User's Manual, Figure 1.3, p. 4)
M68K_SSP, M68K_PC = 0x0007F000, 0x00000400       # the 68000's reset vectors 0 and 1, in sound RAM
M68K_LOOP = 0x528060FC               # ADDQ.L cheviman/saturn-link#1,D0; BRA.S back to it (MC68000 manual: 5280, 60 with displacement -4)
SCU_PPAF, SCU_PPD = 0x25FE0080, 0x25FE0084       # the DSP's program control and program RAM data ports (SCU User's Manual 1.1, 3.3)
PPAF_LE, PPAF_EX = 1 << 15, 1 << 16  # load the PC from P, start the program (scu.h's PCP_LE, PCP_EX)
DSP_NOP, DSP_END = 0x00000000, 0xF0000000        # END: 1111 in bits 31-28, bit 27 clear (scu.cpp's decoding)
# NOP; NOP; END. The engine runs a program in one go when PPAF starts it (system_bus.cpp's _scuDspRun, HLE): the
# slave's loop starts it again at every pass, so the DSP has instructions to step all the time.
DSP_PROGRAM = [DSP_NOP, DSP_NOP, DSP_END]
# #328: the SCSP's DSP, which writes its ring over sound RAM on its own. $400's long word: MEM4MB, and RBL 2 and RBP 0x18,
# the ring the boot ROM leaves; MPRO's step 0 with MWT and NOFL, a word a sample (ST-077-R2, Figure 4.3).
SCSP_RING, RING_BOOT = 0x25B00400, 0x02000118
RING_START, RING_END = 0x30000, 0x3FFFF
SCSP_MPRO_STEP_0, STEP_WRITES = 0x25B00804, 0x40000100
SMPC_SNDOFF = 0x07                   # ST-169-R1, Tables 2.1-2.3, p. 12
SOUND_RAM_LONGS, SOUND_FILL = 0x20000, 0xA5A5A5A5
RING_FRAMES = 60                     # a second: the ring is 32,768 samples, three quarters of one


def MOVL(m, n):
	return 0x2002 | n << 8 | m << 4      # MOV.L Rm,@Rn


def MOVB(m, n):
	return 0x2000 | n << 8 | m << 4      # MOV.B Rm,@Rn


def MOVI(imm, n):
	return 0xE000 | n << 8 | imm         # MOV #imm,Rn


def assemble(at, items):
	"""SH-2 code at `at`: 16-bit opcodes, ("lit", n, value) for MOV.L @(disp,PC),Rn of a literal in the pool after the
	code, ("label", name), ("bt"|"bf", name) for a conditional branch and ("bra"|"bsr", name), whose delay slot is
	the next item (SH7604 manual, tables 2.12-2.16)."""
	labels, address = {}, at
	for item in items:
		if isinstance(item, tuple) and item[0] == "label":
			labels[item[1]] = address
		else:
			address += 2
	literals = [item for item in items if isinstance(item, tuple) and item[0] == "lit"]
	pool = (address + 3) & ~3
	words, address, index = [], at, 0
	for item in items:
		if isinstance(item, int):
			words.append(item)
		elif item[0] == "lit":
			literal = pool + 4 * index
			index += 1
			words.append(0xD000 | item[1] << 8 | (literal - ((address & ~3) + 4)) // 4)
		elif item[0] in ("bt", "bf"):
			disp = (labels[item[1]] - (address + 4)) // 2
			words.append((0x8900 if item[0] == "bt" else 0x8B00) | (disp & 0xFF))
		elif item[0] in ("bra", "bsr"):
			disp = (labels[item[1]] - (address + 4)) // 2
			words.append((0xA000 if item[0] == "bra" else 0xB000) | (disp & 0xFFF))
		else:
			continue
		address += 2
	code = b"".join(struct.pack(">H", w) for w in words)
	code += bytes(pool - (at + len(code)))
	return code + b"".join(struct.pack(">I", item[2]) for item in literals)


def setup_code():
	"""What runs first on both SH-2s: the slave goes to its loop; the master loads the DSP's program, puts the
	68000's loop in sound RAM and issues SNDON, sets the flag and issues SSHON, then goes to the counting loop."""
	return assemble(SETUP_AT, [
		("lit", 1, SLAVE_FLAG), 0x6012,                   # MOV.L @R1,R0
		0x2008, ("bt", "master"),                         # TST R0,R0; BT master
		("lit", 2, SLAVE_AT), 0x422B, 0x0009,             # JMP @R2; NOP
		("label", "master"),
		("lit", 1, SCU_PPAF), ("lit", 0, PPAF_LE), MOVL(0, 1),
		("lit", 2, SCU_PPD), MOVI(0, 0), MOVL(0, 2), MOVL(0, 2), ("lit", 3, DSP_END), MOVL(3, 2),
		("lit", 1, SOUND_RAM), ("lit", 0, M68K_SSP), MOVL(0, 1),
		("lit", 0, M68K_PC), 0x1101,                      # MOV.L R0,@(4,R1)
		("lit", 1, SOUND_RAM + M68K_PC), ("lit", 0, M68K_LOOP), MOVL(0, 1),
		("lit", 1, SMPC_SF), ("lit", 2, SMPC_COMREG),
		MOVI(1, 0), MOVB(0, 1), MOVI(SMPC_SNDON, 0), MOVB(0, 2),
		("label", "wait"), 0x6010, 0xC801, ("bf", "wait"),   # MOV.B @R1,R0; TST #1,R0; BF wait
		("lit", 3, SLAVE_FLAG), MOVI(1, 0), MOVL(0, 3),
		MOVB(0, 1), MOVI(SMPC_SSHON, 0), MOVB(0, 2),
		("lit", 4, CODE_AT), 0x442B, 0x0009,              # JMP @R4; NOP
	])


def slave_code():
	"""The slave's loop: counts in R0, stores the count and starts the DSP's program from PC 0."""
	return assemble(SLAVE_AT, [("lit", 9, SLAVE_COUNT), ("lit", 10, PPAF_LE | PPAF_EX), ("lit", 11, SCU_PPAF), ("label", "loop"),
		0x7001, 0x2902, 0x2BA2,                           # ADD #1,R0; MOV.L R0,@R9; MOV.L R10,@R11
		0xAFFB, 0x0009])                                  # BRA loop; NOP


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
	struct.pack_into(">II", rom, 0, SETUP_AT, RESET_SP)
	setup, slave = setup_code(), slave_code()
	assert SETUP_AT + len(setup) <= SLAVE_AT
	rom[SETUP_AT:SETUP_AT + len(setup)] = setup
	rom[SLAVE_AT:SLAVE_AT + len(slave)] = slave
	pool = (CODE_AT + 2 * len(code) + 3) & ~3
	for i, (n, value) in enumerate(loads):
		literal = pool + 4 * i
		at = CODE_AT + 2 * i
		code[i] = 0xD000 | n << 8 | (literal - ((at & ~3) + 4)) // 4    # MOV.L @(disp,PC),Rn
		struct.pack_into(">I", rom, literal, value)
	for i, word in enumerate(code):
		struct.pack_into(">H", rom, CODE_AT + 2 * i, word)
	return bytes(rom)


def ring_rom(cleared):
	"""A boot ROM that leaves the SCSP's DSP its program and its ring, issues SNDOFF and fills sound RAM (#328);
	`cleared`: with the program taken out before the fill. With it, the PC of the fill's store."""
	items = [("lit", 1, SCSP_MPRO_STEP_0), ("lit", 0, STEP_WRITES), MOVL(0, 1),
		("lit", 2, SCSP_RING), ("lit", 0, RING_BOOT), MOVL(0, 2),
		("lit", 2, SMPC_SF), ("lit", 3, SMPC_COMREG), MOVI(1, 0), MOVB(0, 2), MOVI(SMPC_SNDOFF, 0), MOVB(0, 3)]
	if cleared:
		items += [MOVI(0, 0), MOVL(0, 1)]
	items += [("lit", 1, SOUND_RAM), ("lit", 0, SOUND_FILL), ("lit", 2, SOUND_RAM_LONGS),
		("label", "fill"), MOVL(0, 1), 0x7104, 0x4210, ("bf", "fill"),      # ADD #4,R1; DT R2; BF fill
		0xAFFE, 0x0009]                                                     # BRA to itself; NOP
	rom = bytearray(ROM_BYTES)
	struct.pack_into(">II", rom, 0, CODE_AT, RESET_SP)
	code = assemble(CODE_AT, items)
	rom[CODE_AT:CODE_AT + len(code)] = code
	return bytes(rom), CODE_AT + 2 * items.index(("label", "fill"))


def disc_folder(path):
	"""A disc folder (#15) with nothing to run: the boot ROM above never reads the disc."""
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
		program = [headless] if isinstance(headless, str) else list(headless)
		# The files a call names are inside one folder (#357): the log's, where the tests write theirs.
		if "--files" not in options and cwd is None:
			options = ["--files", os.path.dirname(os.path.abspath(log))] + list(options)
		self.process = subprocess.Popen(program + ["--mcp"] + list(options), stdin=subprocess.PIPE, stdout=subprocess.PIPE,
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
# what a program reads (#166), --dump the store. peek.cpp compares them with the program's own read.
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
		["--files", work, "--proposals", "out", "--gh", sys.executable, "--gh-repo", "owner/name"], where)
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


# #164's addresses in the synthetic program: the master's ADD #1,R0, after the eight literal loads and TVMD's write
# (boot_rom); its first store, MOV.L R0,@R2 into work RAM high, follows it.
MASTER_LOOP = CODE_AT + 2 * (8 + 1)
SLAVE_LOOP = SLAVE_AT + 2 * 3                      # its ADD #1,R0, after its three literal loads
LOOP_PCS = {
	"master": {MASTER_LOOP + 2 * k for k in range(8)},          # ADD, six stores and BRA (its slot runs with it)
	"slave": {SLAVE_LOOP, SLAVE_LOOP + 2, SLAVE_LOOP + 4, SLAVE_LOOP + 6},
	"m68k": {M68K_PC, M68K_PC + 2},
	"scu-dsp": set(range(len(DSP_PROGRAM))),
}
# Breakpoints nothing can meet: an instruction's address is even on the SH-2 and the 68000. A watchpoint on the boot
# ROM's first word: a write there reaches no memory, and no program makes one.
NEVER = [("master", 0x06000001), ("slave", 0x06000001), ("m68k", 0x00000401)]
NEVER_DSP = ("scu-dsp", 0xFF)


def saved(client, path):
	"""save_state into a new file, its bytes."""
	if os.path.exists(path):
		os.remove(path)
	client.data("save_state", {"file": path})
	return contents(path)


def plain_state(headless, work, bios, disc, frames, name, before=None):
	"""A run of `frames` frames through the tools, nobody looking but what `before(client)` does at frame 0."""
	client = Client(headless, os.path.join(work, "mcp-%s.log" % name))
	try:
		client.data("load", {"bios": bios, "disc": disc})
		if before:
			before(client)
		client.data("run", {"frames": frames})
		return saved(client, os.path.join(work, "%s.state" % name))
	finally:
		client.close()


def check_debugging(headless, work, bios, disc, frames, synthetic, control):
	"""#164: steps, breakpoints, watchpoints, every processor's registers, input and save states. A run observed
	through them ends in the plain run's state, byte for byte; the controls show each call does what it says."""
	half = frames // 2
	reference = plain_state(headless, work, bios, disc, frames, "plain")
	if control:
		# A register written at frame `half` must be found in the end state: the comparison can tell runs apart.
		client = Client(headless, os.path.join(work, "mcp-written.log"))
		try:
			client.data("load", {"bios": bios, "disc": disc})
			client.data("run", {"frames": half})
			client.data("write_register", {"cpu": "master", "register": "r5", "value": "25A00200"})
			client.data("run", {"frames": frames - half})
			check(saved(client, os.path.join(work, "written.state")) != reference, "control: a register written is found in the state")
		finally:
			client.close()
		return

	client = Client(headless, os.path.join(work, "mcp-447.log"))
	try:
		listed = {t["name"] for t in client.request("tools/list")["result"]["tools"]}
		check({"write_register", "add_breakpoint", "add_watchpoint", "remove_point", "list_points", "input", "save_state",
			"load_state"} <= listed, "tools/list has #164's tools")
		client.data("load", {"bios": bios, "disc": disc})
		never = [client.data("add_breakpoint", {"cpu": cpu, "address": "%08X" % a})["id"] for cpu, a in NEVER]
		if synthetic:
			never.append(client.data("add_breakpoint", {"cpu": NEVER_DSP[0], "address": "%X" % NEVER_DSP[1]})["id"])
		never.append(client.data("add_watchpoint", {"address": "00000000", "length": 4, "access": "write"})["id"])
		state = client.data("run", {"frames": half})
		check(state["stop"]["kind"] == "frames" and state["frame"] == half and not state["in_frame"],
			"with breakpoints and a watchpoint that never hit, run stops at its frames", json.dumps(state))

		for cpu in (("master", "slave", "m68k", "scu-dsp") if synthetic else ("master",)):
			pcs = []
			for _ in range(3):
				state = client.data("step", {"what": cpu})
				stop = state["stop"]
				check(stop["kind"] == "step" and stop["processor"] == cpu and state["in_frame"], "step one %s instruction" % cpu, json.dumps(stop))
				pcs.append(int(stop["pc"], 16))
			registers = client.data("registers", {"cpu": cpu})[cpu]
			check(int(registers["pc"], 16) == pcs[-1], "the %s's registers give the stop's PC" % cpu, json.dumps(registers))
			if synthetic:
				check(set(pcs) <= LOOP_PCS[cpu] and len(set(pcs)) > 1, "the %s steps through its loop" % cpu, str([hex(p) for p in pcs]))
		first = client.data("step", {"what": "line"})["stop"]
		second = client.data("step", {"what": "line"})["stop"]
		check(first["kind"] == "line" and second["kind"] == "line" and second["line"] != first["line"],
			"step a line, then the next", "%s %s" % (json.dumps(first), json.dumps(second)))
		held = os.path.join(work, "held.state")
		if os.path.exists(held):
			os.remove(held)
		client.tool("save_state", {"file": held}, fails=True)
		shot = os.path.join(work, "held.png")
		if os.path.exists(shot):
			os.remove(shot)
		client.tool("screenshot", {"file": shot}, fails=True)
		check(not os.path.exists(held) and not os.path.exists(shot), "inside a frame a stop holds, a state and a screenshot are refused")
		client.tool("vdp1_list", fails=True)
		state = client.data("run", {"frames": 1})
		check(state["stop"]["kind"] == "frames" and not state["in_frame"] and state["frame"] == half + 1,
			"run 1 ends the held frame", json.dumps(state))
		# #262: every viewer, which redraws and decodes, between two frames; the end state below says they left it so.
		tables = client.data("vdp1_list")["tables"]
		if tables:
			client.tool("vdp1_dots", {"index": 0})
		client.tool("vdp1_dots", {"index": len(tables)}, fails=True)
		client.data("vdp2_screens")
		cycles = client.data("vdp2_cycles")
		check(len(cycles["banks"]) == 4 and cycles["timings"] in (4, 8), "vdp2_cycles: four banks", json.dumps(cycles)[:200])
		for memory in ("vdp1-vram", "vdp2-vram", "cram"):
			client.data("vram_map", {"memory": memory})
		client.tool("vram_map", {"memory": "sound-ram"}, fails=True)
		middle = os.path.join(work, "middle.state")
		saved(client, middle)
		client.data("run", {"frames": frames - half - 1})
		check(saved(client, os.path.join(work, "observed.state")) == reference,
			"stepped on every processor and by lines, breakpoints and a watchpoint set, a state saved: the run ends in the plain run's state, byte for byte")
		points = client.data("list_points")
		check(all(p["hits"] == 0 for p in points["breakpoints"] + points["watchpoints"]), "none of them hit", json.dumps(points))
		check(client.data("load_state", {"file": middle})["frame"] == half + 1, "load_state goes back to the state's frame")
		client.data("run", {"frames": frames - half - 1})
		check(saved(client, os.path.join(work, "again.state")) == reference, "and run on from there, the same state again")
		bad = os.path.join(work, "not.state")
		with open(bad, "wb") as f:
			f.write(b"not a state")
		client.tool("load_state", {"file": bad}, fails=True)
		check(saved(client, os.path.join(work, "kept.state")) == reference, "a file that is not a state is refused, the machine as it was")
		other = os.path.join(work, "kept.bin")
		if os.path.exists(other):
			os.remove(other)
		client.tool("save_state", {"file": other}, fails=True)
		check(not os.path.exists(other), "save_state into a file not ending in .state is refused and writes nothing (the control: kept.state above)")
		for point in never:
			client.data("remove_point", {"id": point})
		client.tool("remove_point", {"id": never[0]}, fails=True)
		check(client.data("list_points") == {"breakpoints": [], "watchpoints": []}, "removed, and removed again is an error")
		if synthetic:
			check_points(client, bios, disc)
			check_registers(client)
	finally:
		code = client.close()
	check(code == 0, "the #164 server ends when stdin does", "exit %d" % code)
	if synthetic:
		check_input(headless, work, bios, disc, frames, reference)
		check_doorbell(headless, work, frames)


# #264: a boot ROM whose slave waits for its doorbell (FTCSR's ICF) and runs a job each time, as Janus's jobs run:
# the emulator runs that job from inside the master's write to the doorbell (system_bus.cpp's doorbell burst).
FTCSR = 0xFFFFFE11                   # the FRT's control/status register (SH7604 manual, 11.2.5); ICF is bit 7
DOORBELL = 0x21000000                # a word written here raises the slave's input capture (tests/debug/gdb/target.c)
RING_PASSES = 0x400                  # passes of the master's delay loop between two rings: the job has long ended
DOORBELL_JOBS = 10


def doorbell_rom():
	"""The master starts the slave and rings it for ever; the slave counts a job per ring in R2 and stores the count.
	Returns the ROM, the job's first instruction's address and the address of the master's ringing store."""
	master = [
		("lit", 1, SLAVE_FLAG), 0x6012,                   # MOV.L @R1,R0
		0x2008, ("bt", "master"),                         # TST R0,R0; BT master
		("lit", 2, SLAVE_AT), 0x422B, 0x0009,             # JMP @R2; NOP
		("label", "master"),
		("lit", 1, SMPC_SF), ("lit", 2, SMPC_COMREG), ("lit", 3, SLAVE_FLAG), ("lit", 7, DOORBELL),
		("lit", 8, RING_PASSES),
		MOVI(1, 0), MOVL(0, 3), MOVB(0, 1), MOVI(SMPC_SSHON, 0), MOVB(0, 2),
		("label", "ring"), 0x6683,                        # MOV R8,R6
		("label", "spin"), 0x4610, ("bf", "spin"),        # DT R6; BF spin
		0x2701,                                           # MOV.W R0,@R7: the doorbell
	]
	store = SETUP_AT + 2 * (len([item for item in master if not (isinstance(item, tuple) and item[0] == "label")]) - 1)
	ring = SETUP_AT + 2 * len([item for item in master[:master.index(("label", "ring"))]
		if not (isinstance(item, tuple) and item[0] == "label")])
	master += [0xA000 | ((ring - (store + 2) - 4) // 2 & 0xFFF), 0x0009]     # BRA ring; NOP
	wait, job = SLAVE_AT + 2 * 3, SLAVE_AT + 2 * 8
	slave = [("lit", 1, FTCSR), ("lit", 9, SLAVE_COUNT), MOVI(0, 2),
		("label", "wait"), 0x6010, 0xC880, ("bt", "wait"),   # MOV.B @R1,R0; TST #0x80,R0; BT wait
		MOVI(0, 0), MOVB(0, 1),                           # ICF written 0 after being read 1
		0x7201, 0x2922,                                   # the job: ADD #1,R2; MOV.L R2,@R9
		0xA000 | ((wait - (job + 4) - 4) // 2 & 0xFFF), 0x0009]             # BRA wait; NOP
	rom = bytearray(ROM_BYTES)
	struct.pack_into(">II", rom, 0, SETUP_AT, RESET_SP)
	for at, items in ((SETUP_AT, master), (SLAVE_AT, slave)):
		code = assemble(at, items)
		assert at != SETUP_AT or at + len(code) <= SLAVE_AT
		rom[at:at + len(code)] = code
	return bytes(rom), job, store


def check_doorbell(headless, work, frames):
	"""#264: a breakpoint and a watchpoint stop the slave in a job the doorbell burst runs, the frame held inside the
	master's write; a run stopped there ten times, and one with a breakpoint never met, end in the plain run's state."""
	rom, job, store = doorbell_rom()
	disc = os.path.join(work, "doorbell-disc")
	disc_folder(disc)
	bios = os.path.join(work, "doorbell-rom.bin")
	with open(bios, "wb") as f:
		f.write(rom)
	reference = plain_state(headless, work, bios, disc, frames, "doorbell-plain")

	def never(client):
		client.data("add_breakpoint", {"cpu": "slave", "address": "06000001"})
	check(plain_state(headless, work, bios, disc, frames, "doorbell-never", never) == reference,
		"a breakpoint on an address the slave never runs stops nothing: the run ends in the plain run's state")

	client = Client(headless, os.path.join(work, "mcp-doorbell.log"))
	try:
		client.data("load", {"bios": bios, "disc": disc})
		point = client.data("add_breakpoint", {"cpu": "slave", "address": "%X" % job})["id"]
		stops = []
		for k in range(DOORBELL_JOBS):
			state = client.data("run", {"frames": 1})
			stop = state["stop"]
			slave = client.data("registers", {"cpu": "slave"})["slave"]
			master = client.data("registers", {"cpu": "master"})["master"]
			stops.append((stop["kind"], stop.get("processor"), int(stop.get("pc", "0"), 16), state["in_frame"],
				int(slave["r"][2], 16), int(master["pc"], 16)))
		expected = [("breakpoint", "slave", job, True, k, store + 2) for k in range(DOORBELL_JOBS)]
		check(stops == expected, "the slave stops at its job's first instruction ten times, jobs 0 to 9 done, "
			"the master still in its write to the doorbell", str(stops))
		check(client.data("list_points")["breakpoints"][0]["hits"] == DOORBELL_JOBS, "and counts ten stops")
		client.data("remove_point", {"id": point})
		point = client.data("add_watchpoint", {"address": "%08X" % SLAVE_COUNT, "length": 4, "cpu": "slave"})["id"]
		stop = client.data("run", {"frames": 1})["stop"]
		master = client.data("registers", {"cpu": "master"})["master"]
		check(stop["kind"] == "watchpoint" and stop["processor"] == "slave" and int(stop["pc"], 16) == job + 4 and
			int(stop["value"], 16) == DOORBELL_JOBS and int(master["pc"], 16) == store + 2,
			"a watchpoint on what the job writes stops it inside the job", json.dumps(stop))
		client.data("remove_point", {"id": point})
		client.data("run", {"frames": frames - client.data("status")["frame"]})
		done = client.data("status")["frame"]
		check(done == frames and saved(client, os.path.join(work, "doorbell-stopped.state")) == reference,
			"stopped in eleven jobs and run on, the plain run's state, byte for byte", str(done))
	finally:
		client.close()


def check_points(client, bios, disc):
	"""The controls of the breakpoints and watchpoints that never hit: set where the program runs, each stops."""
	for cpu, address in (("master", MASTER_LOOP), ("master", CACHE_THROUGH | MASTER_LOOP), ("slave", SLAVE_LOOP),
			("m68k", M68K_PC), ("scu-dsp", 1)):
		point = client.data("add_breakpoint", {"cpu": cpu, "address": "%X" % address})["id"]
		state = client.data("run", {"frames": 2})
		stop = state["stop"]
		check(stop["kind"] == "breakpoint" and stop["processor"] == cpu and stop["id"] == point and state["in_frame"] and
			int(stop["pc"], 16) == address & ~CACHE_THROUGH, "a breakpoint at %s %X stops it there" % (cpu, address), json.dumps(stop))
		check(client.data("list_points")["breakpoints"][0]["hits"] == 1, "and counts the stop")
		client.data("remove_point", {"id": point})
	check(client.data("run", {"frames": 1})["stop"]["kind"] == "frames", "removed, they stop nothing")

	point = client.data("add_watchpoint", {"address": "06000000", "length": 4, "cpu": "master"})["id"]
	stop = client.data("run", {"frames": 1})["stop"]
	master = client.data("registers", {"cpu": "master"})["master"]
	check(stop["kind"] == "watchpoint" and stop["processor"] == "master" and stop["address"] == "26000000" and stop["size"] == 4 and
		stop["access"] == "write" and stop["value"] == master["r"][0] and int(stop["pc"], 16) == MASTER_LOOP + 4,
		"a write watchpoint stops the master after its store, with the address, the size and the value", json.dumps(stop))
	client.data("remove_point", {"id": point})
	# A condition on the value written (#92): the master stores its count, so it stops at the one asked for.
	want = master["r"][0]
	want = "%08X" % (int(want, 16) + 3)
	point = client.data("add_watchpoint", {"address": "06000000", "length": 4, "cpu": "master", "value": want})["id"]
	stop = client.data("run", {"frames": 1})["stop"]
	check(stop["kind"] == "watchpoint" and stop["value"] == want, "a watchpoint with a value stops at that write alone", json.dumps(stop))
	listed_point = client.data("list_points")["watchpoints"][0]
	check(listed_point["value"] == want and listed_point["hits"] == 1, "and is listed with it", json.dumps(listed_point))
	client.data("remove_point", {"id": point})
	point = client.data("add_watchpoint", {"address": "06000000", "length": 4, "cpu": "master", "value": want, "differs": True})["id"]
	stop = client.data("run", {"frames": 1})["stop"]
	check(stop["kind"] == "watchpoint" and stop["value"] != want, "differs: it stops at a write of another value", json.dumps(stop))
	client.data("remove_point", {"id": point})
	# Stop on the nth (#92): the third store of the master's count from here, and the fourth pass of its loop.
	before = int(client.data("registers", {"cpu": "master"})["master"]["r"][0], 16)
	point = client.data("add_watchpoint", {"address": "06000000", "length": 4, "cpu": "master", "nth": 3})["id"]
	stop = client.data("run", {"frames": 1})["stop"]
	listed_point = client.data("list_points")["watchpoints"][0]
	check(stop["kind"] == "watchpoint" and int(stop["value"], 16) == before + 3 and listed_point["hits"] == 3 and listed_point["nth"] == 3,
		"a watchpoint of nth 3 stops at the third write", "%s %s %X" % (json.dumps(stop), json.dumps(listed_point), before))
	client.data("remove_point", {"id": point})
	point = client.data("add_breakpoint", {"cpu": "master", "address": "%X" % MASTER_LOOP, "nth": 4})["id"]
	stop = client.data("run", {"frames": 1})["stop"]
	listed_point = client.data("list_points")["breakpoints"][0]
	check(stop["kind"] == "breakpoint" and listed_point["hits"] == 4 and listed_point["nth"] == 4,
		"a breakpoint of nth 4 stops at the fourth time", "%s %s" % (json.dumps(stop), json.dumps(listed_point)))
	client.data("remove_point", {"id": point})
	# The code around the PC and the trace, over this test's own boot ROM.
	code = client.data("disassemble", {"cpu": "master", "address": "%08X" % MASTER_LOOP, "count": 2})["lines"]
	check(code[0]["text"] == "add #1,r0" and code[1]["text"] == "mov.l r0,@r2", "the master's loop is disassembled", json.dumps(code))
	trace = client.data("trace", {"cpu": "master"})["lines"]
	check(len(trace) == 16 and any(l["text"] == "add #1,r0" for l in trace), "the trace holds the loop's instructions", json.dumps(trace))
	point = client.data("add_watchpoint", {"address": "06080000", "cpu": "master"})["id"]
	check(client.data("run", {"frames": 1})["stop"]["kind"] == "frames", "the slave's stores don't stop a watchpoint of the master's")
	client.data("remove_point", {"id": point})
	point = client.data("add_watchpoint", {"address": "06080002", "length": 2, "cpu": "slave"})["id"]
	stop = client.data("run", {"frames": 1})["stop"]
	check(stop["kind"] == "watchpoint" and stop["processor"] == "slave" and stop["address"] == "26080000",
		"a watchpoint of the slave's, on part of its store, stops it", json.dumps(stop))
	client.data("remove_point", {"id": point})
	client.data("run", {"frames": 1})

	# From the power-on: both SH-2s read the flag at their reset (the master at once, the slave after SSHON); only the
	# master writes it.
	client.data("load", {"bios": bios, "disc": disc})
	read = client.data("add_watchpoint", {"address": "%08X" % (SLAVE_FLAG & ~CACHE_THROUGH), "access": "read"})["id"]
	first = client.data("run", {"frames": 1})
	second = client.data("run", {"frames": 1})
	check(first["stop"]["kind"] == "watchpoint" and first["stop"]["processor"] == "master" and first["stop"]["access"] == "read" and
		first["stop"]["address"] == "%08X" % SLAVE_FLAG and second["stop"]["processor"] == "slave",
		"a read watchpoint stops the master, then the slave, at their reads of the flag",
		"%s %s" % (json.dumps(first["stop"]), json.dumps(second["stop"])))
	client.data("remove_point", {"id": read})
	client.data("load", {"bios": bios, "disc": disc})
	write = client.data("add_watchpoint", {"address": "%08X" % SLAVE_FLAG, "access": "write"})["id"]
	stop = client.data("run", {"frames": 1})["stop"]
	check(stop["kind"] == "watchpoint" and stop["processor"] == "master" and stop["value"] == "00000001",
		"a write watchpoint on it stops only at the master's write of 1", json.dumps(stop))
	client.data("remove_point", {"id": write})
	client.tool("add_watchpoint", {"address": "06000000", "length": 0}, fails=True)
	client.tool("add_watchpoint", {"address": "06000000", "access": "execute"}, fails=True)
	client.tool("add_breakpoint", {"cpu": "scsp", "address": "0"}, fails=True)
	check(True, "a watchpoint of no bytes or of another access, a breakpoint on another chip, are refused")


def check_registers(client):
	"""write_register on each processor, read back; what a CPU has no place for is refused."""
	client.data("run", {"frames": 2})
	writes = client.data("status")["writes"]
	written = client.data("write_register", {"cpu": "master", "register": "r5", "value": "12345678"})["master"]
	check(written["r5"] == "12345678" and client.data("registers", {"cpu": "master"})["master"]["r"][5] == "12345678",
		"write the master's R5, and read it back")
	check(client.data("write_register", {"cpu": "slave", "register": 22, "value": "F0"})["slave"]["sr"] == "000000F0",
		"the slave's SR by its index, 22 (gdb's order)")
	check(client.data("write_register", {"cpu": "m68k", "register": "d3", "value": "CAFEF00D"})["m68k"]["d3"] == "CAFEF00D",
		"the 68000's D3")
	check(client.data("write_register", {"cpu": "scu-dsp", "register": "ac", "value": "123456789ABC"})["scu-dsp"]["ac"] == "123456789ABC",
		"the DSP's 48-bit AC")
	check(client.data("status")["writes"] == writes + 4, "each write is counted")
	for refused in ({"cpu": "master", "register": "sr", "value": "400"}, {"cpu": "master", "register": "pc", "value": "06000001"},
			{"cpu": "master", "register": 23, "value": "0"}, {"cpu": "master", "register": "r0", "value": "123456789"},
			{"cpu": "m68k", "register": "sr", "value": "FFFF"}, {"cpu": "m68k", "register": "pc", "value": "401"},
			{"cpu": "scu-dsp", "register": "ct0", "value": "40"}, {"cpu": "scsp", "register": "r0", "value": "0"}):
		client.tool("write_register", refused, fails=True)
	check(client.data("status")["writes"] == writes + 4, "SR bits an SH-2 or the 68000 has no place for, odd PCs, a register past the layout, a value too wide and another chip are refused, nothing written")
	m68k = client.data("registers", {"cpu": "m68k"})["m68k"]
	dsp = client.data("registers", {"cpu": "scu-dsp"})["scu-dsp"]
	check(list(m68k) == ["d%d" % i for i in range(8)] + ["a%d" % i for i in range(8)] + ["sr", "pc"] and
		list(dsp) == ["pc", "top", "lop", "ct0", "ct1", "ct2", "ct3", "rx", "ry", "ra0", "wa0", "ac", "p"],
		"the 68000's and the DSP's registers in their documented order")


def check_input(headless, work, bios, disc, frames, reference):
	"""A pad set now or before a frame lands in the SMPC's port, which the state holds."""
	half = frames // 2
	pressed = {"port": 1, "pressed": ["A", "start", "r"]}

	def set_now(client):
		client.data("run", {"frames": half})
		answer = client.data("input", pressed)
		check(answer["a"] == "F3" and answer["b"] == "7F" and answer["kind"] == "pad", "input: A and Start clear their bits of the first byte, R of the second", json.dumps(answer))

	def set_before(client):
		answer = client.data("input", dict(pressed, frame=half))
		check(answer["scheduled"] == 1, "input before a frame is kept for it")
		client.data("run", {"frames": half})
		client.tool("input", dict(pressed, frame=half - 1), fails=True)
		check(True, "input for a frame that began is refused")

	now = plain_state(headless, work, bios, disc, frames - half, "input-now", set_now)
	before = plain_state(headless, work, bios, disc, frames - half, "input-before", set_before)
	check(now == before, "set before frame %d or at its start, the same state" % half)
	check(now != reference, "control: and not the state without it")


def check_ring_notices(headless, work, disc):
	"""#328: the DSP's ring over the program's sound RAM, told by load's dsp_ring_notices and by the command line."""
	bios, store = {}, 0
	for name, cleared in (("filled", False), ("cleared", True)):
		image, at = ring_rom(cleared)
		if not cleared:
			store = at
		bios[name] = os.path.join(work, "ring-%s.bin" % name)
		with open(bios[name], "wb") as f:
			f.write(image)

	client = Client(headless, os.path.join(work, "mcp-ring.log"))
	try:
		loaded = client.data("load", {"bios": bios["filled"], "disc": disc, "dsp_ring_notices": True})
		check(loaded["dsp_ring_notices"] == [], "dsp_ring_notices: none before the first frame", json.dumps(loaded))
		ran = client.data("run", {"frames": RING_FRAMES, "hashes": True})
		notices = client.data("status")["dsp_ring_notices"]
		check(len(notices) == 1, "SNDOFF and sound RAM filled under the DSP's program: one notice", json.dumps(notices))
		one = notices[0]
		check(int(one["ring_start"], 16) == RING_START and int(one["ring_end"], 16) == RING_END and
			RING_START <= int(one["address"], 16) <= RING_END and 0 <= one["frame"] < RING_FRAMES, "its ring, its byte and its frame", json.dumps(one))
		check(one["writer"] == "master" and int(one["pc"], 16) == store, "written by the master's fill, at its store's PC", json.dumps(one))
		check(client.read_memory(0x05A00000 + int(one["address"], 16), 1) != bytes([SOUND_FILL & 0xFF]), "and the byte is lost")
		client.data("step_back", {"what": "frame"})
		check(client.data("run", {"frames": 1})["frame"] == RING_FRAMES and client.data("status")["dsp_ring_notices"] == notices,
			"a step back and the frame again give it no second time")
		check("dsp_ring_notices" not in client.data("load", {"bios": bios["filled"], "disc": disc}), "a load without it: the status has none")
		plain = client.data("run", {"frames": RING_FRAMES, "hashes": True})
		check(len(plain["hashes"]) == RING_FRAMES and plain["hashes"] == ran["hashes"], "and every frame's picture and state are the same")
		client.data("load", {"bios": bios["cleared"], "disc": disc, "dsp_ring_notices": True})
		client.data("run", {"frames": RING_FRAMES})
		check(client.data("status")["dsp_ring_notices"] == [], "MPRO cleared before the fill: none")
		client.tool("load", {"bios": bios["filled"], "disc": disc, "dsp_ring_notices": 1}, fails=True)
		check(True, "dsp_ring_notices is true or false")
	finally:
		client.close()

	def said(name, *arguments):
		command = [headless, disc, str(RING_FRAMES), bios[name]] + list(arguments)
		err = subprocess.run(command, cwd=work, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, check=True).stderr
		return [line for line in err.decode("utf-8", "replace").splitlines() if "ring" in line and line.startswith("HEADLESS: ")]

	lines = said("filled", "--dsp-ring-notices")
	check(lines == ["HEADLESS: frame %d: the SCSP's DSP wrote its ring buffer over sound RAM 0x%s, written by the master SH-2 at PC 0x%s "
		"(ring 0x%05X-0x%05X)" % (one["frame"], one["address"], one["pc"], RING_START, RING_END), "HEADLESS: --dsp-ring-notices: 1 given"],
		"--dsp-ring-notices says the same one on stderr", str(lines))
	lines = said("cleared", "--dsp-ring-notices")
	check(lines == ["HEADLESS: --dsp-ring-notices: 0 given"], "and with MPRO cleared none", str(lines))
	check(said("filled") == [], "without the option nothing is said")


def check_names(headless, work, bios):
	"""#356: the disc's folder, its .bin and the server's --bios with names no code page has or that are outside ASCII,
	and a message that carries a cue's bytes in a code page: every line is UTF-8 (Client.answer decodes strictly)."""
	where = os.path.join(work, "names \u00e9")
	odd = os.path.join(where, "\uf03e")
	shutil.rmtree(where, ignore_errors=True)
	os.makedirs(odd)
	with open(os.path.join(odd, "\uf03e.bin"), "wb") as f:
		f.write((b"SEGA SEGASATURN " + bytes(2032)) * 24)
	cue = "  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n"
	with open(os.path.join(odd, "play.cue"), "wb") as f:
		f.write(('FILE "\uf03e.bin" BINARY\n' + cue).encode("utf-8"))
	with open(os.path.join(where, "page.cue"), "wb") as f:
		f.write(b'FILE "caf\xe9.bin" BINARY\n' + cue.encode("ascii"))
	own_bios = os.path.join(where, "bios.bin")
	shutil.copyfile(bios, own_bios)
	client = Client(headless, os.path.join(work, "mcp-names.log"), ["--bios", own_bios])
	try:
		state = client.data("load", {"disc": os.path.join(odd, "play.cue")})
		check(state["loaded"], "a disc and a --bios with names outside ASCII load", json.dumps(state))
		check(client.data("load", {"disc": odd})["loaded"], "and its folder")
		text = client.tool("load", {"disc": os.path.join(where, "page.cue")}, fails=True)["content"][0]["text"]
		check("caf" in text, "a cue's missing file is named, in UTF-8", text)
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
	# With --bios and --disc, a game's files too.
	files = work if synthetic else os.path.commonpath([work, bios, disc])
	client = Client(headless, os.path.join(work, "mcp.log"), ["--files", files, "--proposals", proposals])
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
			check_debugging(headless, work, bios, disc, frames, synthetic, True)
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
		# The SH-2's own on-chip modules (#166): FRT's TIER is H'01 at reset (SH7604 manual, 11.2.4); the purge area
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
	if not options.control:
		check_debugging(headless, work, bios, disc, frames, synthetic, False)
		check_ring_notices(headless, work, disc)
		check_names(headless, work, bios)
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
