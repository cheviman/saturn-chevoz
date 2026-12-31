#!/usr/bin/env python3
"""
Name:         alerts.py
Description:  The events worth a look and a model's notes on them (#8, debug/event_watch.h, debug/annotator.h), on boot
              ROMs of our own, hand assembled here: a wait on a register or a flag nothing changes is named with its chip,
              loops that go on aren't, an undefined instruction, a write no device takes and a breakpoint are told, a
              stub server of this script gets the context and its note comes back, and the frame hashes and the final
              state are the same with the annotator off, on, absent, slow or answering rubbish.
Version:      0.1.1
Created:      26-12-2026
Modified:     31-12-2026 (0.1.1: what the context says of the wait, #8), 26-12-2026
Author:       Sebastian Toyos

Usage: alerts.py <chevoz_headless> <work folder>
"""

import re
import shutil
import json
import socket
import struct
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import se_live

CODE_AT = 0x200
SPIN_AT = 0x180
STACK = 0x06100000
NOP = 0x0009
UNDEFINED = 0xFFFF
FRAMES = 60
WAIT = 30
# The chips' registers, cache-through (SCU User's Manual, Figure 1.3).
SMPC_SF = 0x20100063                    # ST-169-R1
VDP1_EDSR = 0x25D00010                  # ST-013-R3 4
VDP2_TVMD = 0x25F80000                  # ST-058-R2 2
VDP2_TVSTAT = 0x25F80004
FLAG = 0x26010000                       # work RAM high
NOTHING = 0x25000000                    # A-bus: no device, 05000000 on the bus
CCR = 0xFFFFFE92
SMPC_COMREG = 0x2010001F                # ST-169-R1: SSHON is command 02H
BCR1 = 0xFFFFFFE0                       # SH7604 hardware manual 7.2: bit 15 is 1 on the slave
FTCSR = 0xFFFFFE11                      # SH7604 hardware manual 11.2: bit 7 is ICF
WALKED = 0x06020000                     # work RAM high, through the cache
WALK_BLOCK, WALK_BLOCKS = 64, 2200


class Asm:
	"""The SH-2 instructions these programs use (SH7604 hardware manual, tables 2.12-2.17), with a literal pool."""
	def __init__(self):
		self.code, self.literals, self.branches, self.labels = [], [], [], {}

	def op(self, word):
		self.code.append(word)

	def label(self, name):
		self.labels[name] = len(self.code)

	def load(self, n, value):           # MOV.L @(disp,PC),Rn
		self.literals.append((len(self.code), n, value))
		self.op(0)

	def branch(self, word, to):         # BT 89dd, BF 8Bdd, BRA Addd (with its slot)
		self.branches.append((len(self.code), word, to))
		self.op(0)
		if word == 0xA000:
			self.op(NOP)

	def read(self, size, m, n):         # MOV.B/W/L @Rm,Rn
		self.op(0x6000 | n << 8 | m << 4 | {1: 0, 2: 1, 4: 2}[size])

	def write(self, size, m, n):        # MOV.B/W/L Rm,@Rn
		self.op(0x2000 | n << 8 | m << 4 | {1: 0, 2: 1, 4: 2}[size])

	def rom(self):
		rom = bytearray(512 * 1024)
		for vector in range(0, 128):
			struct.pack_into(">I", rom, vector * 4, SPIN_AT)
		struct.pack_into(">IIII", rom, 0, CODE_AT, STACK, CODE_AT, STACK)
		struct.pack_into(">HH", rom, SPIN_AT, 0xAFFE, NOP)      # BRA self
		code = list(self.code)
		if len(code) % 2:
			code.append(NOP)
		for k, (at, n, value) in enumerate(self.literals):
			pc = CODE_AT + at * 2
			target = CODE_AT + len(code) * 2 + k * 4
			code[at] = 0xD000 | n << 8 | (target - ((pc & ~3) + 4)) // 4
		for at, word, to in self.branches:
			disp = self.labels[to] - (at + 2)
			code[at] = word | disp & (0xFFF if word == 0xA000 else 0xFF)
		for i, word in enumerate(code):
			struct.pack_into(">H", rom, CODE_AT + i * 2, word)
		for k, (_, _, value) in enumerate(self.literals):
			struct.pack_into(">I", rom, CODE_AT + len(code) * 2 + k * 4, value)
		return bytes(rom)


def poll(address, size, mask):
	"""Waits for a bit of `address` that never comes."""
	a = Asm()
	a.load(1, address)
	a.label("loop")
	a.read(size, 1, 0)
	a.op(0xC800 | mask)                 # TST #imm,R0
	a.branch(0x8900, "loop")            # BT: while the bit is 0
	return a.rom()


def counting(in_memory):
	"""Reads the same register forever, but counts its passes: a loop that goes on."""
	a = Asm()
	a.load(1, SMPC_SF)
	a.load(2, FLAG)
	a.label("loop")
	a.read(1, 1, 0)
	if in_memory:
		a.read(4, 2, 3)
		a.op(0x7301)                    # ADD #1,R3
		a.write(4, 3, 2)
		a.op(0xE300)                    # MOV #0,R3: nothing left in the registers
	else:
		a.op(0x7401)                    # ADD #1,R4
	a.branch(0xA000, "loop")
	return a.rom()


def walking():
	"""Reads one register and, at each pass, the next long of work RAM, its pointer kept in memory."""
	a = Asm()
	a.load(1, SMPC_SF)
	a.load(2, FLAG)
	a.load(5, FLAG + 0x100)
	a.write(4, 5, 2)
	a.label("loop")
	a.read(1, 1, 0)
	a.read(4, 2, 3)
	a.read(4, 3, 6)
	a.op(0x7304)                        # ADD #4,R3
	a.write(4, 3, 2)
	a.op(0xE300)                        # MOV #0,R3
	a.branch(0xA000, "loop")
	return a.rom()


def changing():
	"""Waits for TVSTAT's VBLANK to come and to go, over and over: its value changes."""
	a = Asm()
	a.load(1, VDP2_TVSTAT)
	a.label("out")
	a.read(2, 1, 0)
	a.op(0xC808)
	a.branch(0x8900, "out")
	a.label("in")
	a.read(2, 1, 0)
	a.op(0xC808)
	a.branch(0x8B00, "in")
	a.branch(0xA000, "out")
	return a.rom()


def crowded():
	"""Waits on SF all of each frame but once, at V-blank, when it reads 140,800 bytes it reads no other way: more
	(instruction, address) pairs in one frame than the 131,072 the watch once bounded its table at, forgetting the waits
	with them. The cache is on (CCR's CE, SH7604 hardware manual 8.2) so the walk fits in a frame."""
	a = Asm()
	a.load(1, CCR)
	a.op(0xE001)                        # MOV #1,R0
	a.write(1, 0, 1)
	a.load(1, VDP2_TVMD)                # DISP on: with the display off TVSTAT's VBLANK stays 1 (ST-058-R2)
	a.load(0, 0x8000)
	a.write(2, 0, 1)
	a.load(5, SMPC_SF)
	a.load(1, VDP2_TVSTAT)
	a.label("wait")
	a.read(1, 5, 2)
	a.read(2, 1, 0)
	a.op(0xC808)                        # TST #8,R0: VBLANK
	a.op(0xE000)                        # MOV #0,R0: the passes are alike
	a.branch(0x8900, "wait")
	a.load(3, WALKED)
	a.load(4, WALK_BLOCKS)
	a.label("walk")
	for _ in range(WALK_BLOCK):
		a.op(0x6034)                    # MOV.B @R3+,R0
	a.op(0x4410)                        # DT R4
	a.branch(0x8B00, "walk")
	a.op(0xE000)
	a.op(0xE300)                        # MOV #0,R3
	a.branch(0xA000, "wait")
	return a.rom()


def slave_polls(address):
	"""The master switches the slave SH-2 on and counts for ever; the slave waits for bit 7 of the byte at `address`."""
	a = Asm()
	a.load(1, BCR1)
	a.read(4, 1, 0)
	a.load(2, 0x8000)
	a.op(0x2028)                        # TST R2,R0
	a.branch(0x8B00, "slave")           # BF: bit 15 set
	a.load(1, SMPC_SF)
	a.op(0xE001)                        # MOV #1,R0
	a.write(1, 0, 1)
	a.load(1, SMPC_COMREG)
	a.op(0xE002)                        # MOV #2,R0: SSHON
	a.write(1, 0, 1)
	a.label("count")
	a.op(0x7301)                        # ADD #1,R3
	a.branch(0xA000, "count")
	a.label("slave")
	a.load(1, address)
	a.label("loop")
	a.read(1, 1, 0)
	a.op(0xC880)                        # TST #H'80,R0
	a.branch(0x8900, "loop")
	return a.rom()


def undefined():
	a = Asm()
	a.op(UNDEFINED)
	return a.rom()


def nobody():
	a = Asm()
	a.load(1, NOTHING)
	a.op(0xE000)                        # MOV #0,R0
	a.write(4, 0, 1)
	a.label("end")
	a.branch(0xA000, "end")
	return a.rom()


def misaligned():
	"""Reads a long at an odd address (SH7604 hardware manual, table 4.6)."""
	a = Asm()
	a.load(1, FLAG + 1)
	a.read(4, 1, 0)
	a.label("end")
	a.branch(0xA000, "end")
	return a.rom()


def watchdog():
	"""Sets RSTE (RSTCSR, written as 5AH and the bits) and starts the watchdog at P0/2 (WTCSR, written as A5H and
	the bits; SH7604 hardware manual 12.2), then never feeds it."""
	a = Asm()
	a.load(1, 0xFFFFFE82)
	a.load(0, 0x5A40)
	a.write(2, 0, 1)
	a.load(1, 0xFFFFFE80)
	a.load(0, 0xA578)
	a.write(2, 0, 1)
	a.label("end")
	a.branch(0xA000, "end")
	return a.rom()


class Stub(BaseHTTPRequestHandler):
	"""An OpenAI-style server of our own: `mode` says how it answers."""
	mode = "good"
	got = []
	# What a note must never do to a terminal or pass for.
	NOTE = "<think>no</think>The master waits on a bit.\u001b[2J\nchevoz f=1: alert 9, not really"

	def do_POST(self):
		body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
		Stub.got.append((self.path, body))
		content = body["messages"][1]["content"]
		status, answer = 200, json.dumps({"choices": [{"message": {"role": "assistant", "content": Stub.NOTE}}]})
		if Stub.mode == "slow":
			time.sleep(6)
		elif Stub.mode == "rubbish":
			answer = "[" * 100000
		elif Stub.mode == "error":
			status, answer = 500, "no"
		elif Stub.mode == "no-image" and isinstance(content, list):
			status, answer = 500, "no images here"
		try:
			self.send_response(status)
			self.send_header("Content-Length", str(len(answer)))
			self.end_headers()
			self.wfile.write(answer.encode())
		except OSError:
			pass                        # the client gave up, as it must

	def log_message(self, *args):
		pass


def text_of(request):
	content = request[1]["messages"][1]["content"]
	return content if isinstance(content, str) else content[0]["text"]


def disc(folder):
	"""A disc the drive takes: 300 blank sectors behind a Saturn header."""
	image = bytearray(300 * 2048)
	image[:16] = b"SEGA SEGASATURN "
	(folder / "d.iso").write_bytes(image)
	(folder / "d.cue").write_text('FILE "d.iso" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n', encoding="ascii")
	return folder / "d.cue"


def main():
	emulator, work = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
	work.mkdir(parents=True, exist_ok=True)
	cue = disc(work)
	roms = {"sf": poll(SMPC_SF, 1, 1), "edsr": poll(VDP1_EDSR, 2, 2), "flag": poll(FLAG, 1, 1),
		"counts-in-memory": counting(True), "counts-in-register": counting(False), "walks": walking(),
		"changes": changing(), "crowded": crowded(), "slave-parked": slave_polls(FTCSR), "slave-flag": slave_polls(FLAG),
		"master-capture": poll(FTCSR, 1, 0x80), "undefined": undefined(), "nobody": nobody(), "misaligned": misaligned(),
		"watchdog": watchdog()}
	for name, rom in roms.items():
		(work / f"{name}.bin").write_bytes(rom)
	server = ThreadingHTTPServer(("127.0.0.1", 0), Stub)
	server.daemon_threads = True
	threading.Thread(target=server.serve_forever, daemon=True).start()
	url = f"http://127.0.0.1:{server.server_address[1]}"
	failures = []

	def check(ok, what, log=""):
		print(("ok    " if ok else "FAIL  ") + what)
		if not ok:
			failures.append(what)
			print(log[-3000:])

	def run(rom, options, tag, frames=FRAMES):
		hashes, state = work / f"{tag}.hashes", work / f"{tag}.state"
		done = subprocess.run([str(emulator), str(cue), str(frames), str(work / f"{rom}.bin"), "--frame-hashes", str(hashes),
			"--save-state", f"{frames}:{state}", "--log", *options], capture_output=True, text=True, errors="replace", timeout=300)
		check(done.returncode == 0, f"{tag}: runs", done.stderr)
		alerts = [line for line in done.stderr.splitlines() if re.match(r"chevoz f=\d+: alert \d+, ", line)]
		return alerts, done.stderr, (hashes.read_bytes(), state.read_bytes()) if done.returncode == 0 else None

	watch = ["--alert-wait-frames", str(WAIT)]
	# The wait is named, with no model.
	for rom, words in (("sf", "SMPC SF (20100063)"), ("edsr", "VDP1 EDSR (25D00010)"), ("flag", "work RAM high (26010000)")):
		alerts, log, _ = run(rom, watch, f"{rom}-wait")
		check(len(alerts) == 1 and f"chevoz f={WAIT}: alert 1, stuck-wait: master waits on {words}" in alerts[0],
			f"{rom}: the wait on {words} at frame {WAIT}", log)
	alerts, log, _ = run("sf", ["--alerts"], "sf-default", 320)
	check(len(alerts) == 1 and "f=300: alert 1, stuck-wait" in alerts[0], "the default wait is 300 frames", log)
	# The controls: loops that go on.
	for rom in ("counts-in-memory", "counts-in-register", "walks", "changes"):
		alerts, log, _ = run(rom, watch, rom)
		check(not alerts, f"{rom}: not a stuck wait", log)
	alerts, log, _ = run("crowded", watch, "crowded")
	check(len(alerts) == 1 and f"chevoz f={WAIT}: alert 1, stuck-wait: master waits on SMPC SF (20100063)" in alerts[0],
		"a wait in frames of more than 131,072 distinct reads is named", log)
	# A slave waiting for the master's input capture (FTCSR's ICF) is waiting for work: not told. The controls: the same
	# slave waiting on memory, and the master waiting on its own ICF.
	alerts, log, _ = run("slave-parked", watch, "slave-parked", 100)
	check(not alerts, "a slave parked on its ICF waits for work: not told", log)
	alerts, log, _ = run("slave-flag", watch, "slave-flag", 100)
	check(len(alerts) == 1 and "stuck-wait: slave waits on work RAM high (26010000)" in alerts[0],
		"control: the slave's wait on memory is told", log)
	alerts, log, _ = run("master-capture", watch, "master-capture", 100)
	check(len(alerts) == 1 and "stuck-wait: master waits on SH-2 on-chip FRT FTCSR (FFFFFE11)" in alerts[0],
		"control: the master's wait on its ICF is told", log)
	alerts, log, _ = run("undefined", ["--alerts"], "undefined")
	check(len(alerts) == 1 and "illegal-opcode: master: undefined code FFFF at PC 00000200 (vector 4)" in alerts[0],
		"an undefined instruction is told", log)
	alerts, log, _ = run("nobody", ["--alerts"], "nobody")
	check(len(alerts) == 1 and "unknown-write" in alerts[0] and "(05000000)" in alerts[0], "a write no device takes is told", log)

	alerts, log, _ = run("misaligned", ["--alerts"], "misaligned")
	check(len(alerts) == 1 and "address-error: master: address error, 4 byte(s) at work RAM high (26010001)" in alerts[0],
		"an address error is told", log)
	alerts, log, _ = run("watchdog", ["--alerts"], "watchdog")
	check(len(alerts) == 1 and "watchdog-reset: master" in alerts[0], "a watchdog's reset is told", log)

	# Off, log and stop (#92). Off says nothing and changes nothing; stop ends the run at that frame and dumps.
	_, _, plain_nobody = run("nobody", [], "nobody-plain")
	alerts, log, result = run("nobody", ["--alert", "unknown-write=off"], "nobody-off")
	check(not alerts and result == plain_nobody, "a kind set to off is not told, and the machine is the same", log)
	dumps = work / "dumps"
	shutil.rmtree(dumps, ignore_errors=True)
	done = subprocess.run([str(emulator), str(cue), str(FRAMES), str(work / "sf.bin"), "--frame-hashes", str(work / "stop.hashes"),
		"--log", *watch, "--alert", "stuck-wait=stop", "--alert-dump", str(dumps)], capture_output=True, text=True, errors="replace",
		timeout=300)
	folder = dumps / f"alert-1-stuck-wait-f{WAIT}"
	check(done.returncode == 0 and f"ended the run at frame {WAIT}" in done.stderr
		and len((work / "stop.hashes").read_text().splitlines()) == WAIT, "stop: the run ends at the alert's frame", done.stderr)
	check(folder.is_dir() and {"alert.txt", "screen.png", "wram-high.bin", "wram-low.bin", "vdp1-vram.bin", "vdp2-vram.bin",
		"sound-ram.bin"} <= {p.name for p in folder.iterdir()} and "master SH-2: PC=" in (folder / "alert.txt").read_text()
		and (folder / "wram-high.bin").stat().st_size == 0x100000, "stop: and dumps the machine", done.stderr)
	done = subprocess.run([str(emulator), str(cue), "1", str(work / "sf.bin"), "--alert", "stuck-wait=halt"], capture_output=True,
		text=True, timeout=60)
	check(done.returncode == 2 and "off|log|stop" in done.stderr, "control: a mode there isn't is refused", done.stderr)

	# The alerts are the log's lines: without --log, a run says only where they are.
	done = subprocess.run([str(emulator), str(cue), str(FRAMES), str(work / "sf.bin"), *watch], capture_output=True, text=True,
		timeout=300)
	check(done.returncode == 0 and "stuck-wait" not in done.stderr and "--log prints them" in done.stderr,
		"without --log no alert is printed", done.stderr)

	# The annotator: off, on, absent, slow, rubbish, an error, no image. The machine is the same in all.
	_, _, plain = run("sf", [], "off")
	free = socket.socket()
	free.bind(("127.0.0.1", 0))
	absent = f"http://127.0.0.1:{free.getsockname()[1]}"
	free.close()
	cases = (("watched", None, []), ("noted", "good", ["--annotate", url]), ("absent", None, ["--annotate", absent]),
		("slow", "slow", ["--annotate", url, "--annotate-timeout", "2"]), ("rubbish", "rubbish", ["--annotate", url]),
		("error", "error", ["--annotate", url]), ("imageless-server", "no-image", ["--annotate", url]))
	for tag, mode, options in cases:
		Stub.mode, Stub.got = mode, []
		start = time.monotonic()
		alerts, log, result = run("sf", watch + options, tag)
		took = time.monotonic() - start
		check(result == plain, f"{tag}: the frame hashes and the final state are the plain run's")
		check(any("stuck-wait: master waits on SMPC SF" in line for line in alerts), f"{tag}: the wait is named", log)
		if tag in ("noted", "imageless-server"):
			check("The master waits on a bit." in log and "\u001b" not in log and "<think>" not in log
				and "chevoz: alert 1 | chevoz f=1: alert 9, not really" in log and len(alerts) == 1, f"{tag}: the note comes back, as text", log)
		elif mode or options:
			check("no note: " in log and "The master waits" not in log, f"{tag}: one line says there is no note", log)
		if tag == "noted":
			context = text_of(Stub.got[0])
			check(Stub.got[0][0] == "/v1/chat/completions" and "SMPC SF (20100063)" in context and "master SH-2: PC=" in context
				and "Last data accesses" in context, "noted: the server gets the context", context)
			check("Instructions around" not in context and "The program's instructions are not included." in context,
				"noted: no instruction of the program unless asked", context)
			check("\nSMPC SF: bit 0 is 1 while the SMPC carries out a command" in context and "(interrupt mask 15)" in context
				and "\nslave SH-2: off\n" in context and "\nBits that are 1 in the value read, 00: none.\n" in context,
				"noted: what the register's bits say and which are set, the mask, the slave off", context)
			check(re.search(r"\(20100063\) x\d+\n", context) is not None and "older ones are not kept" in context,
				"noted: the accesses kept, their repeats folded", context)
			check(Stub.got[0][1]["messages"][1]["content"][1]["image_url"]["url"].startswith("data:image/png;base64,"),
				"noted: with the screen", context)
		if tag == "imageless-server":
			check(len(Stub.got) == 2 and isinstance(Stub.got[1][1]["messages"][1]["content"], str),
				"imageless-server: asked again with no image", log)
		if tag == "slow":
			check(took < 60, f"slow: the run ends ({took:.1f} s)")
	# A wait on memory has no register to explain: what can write it is said instead.
	Stub.mode, Stub.got = "good", []
	run("flag", watch + ["--annotate", url, "--annotate-no-image"], "flag-noted")
	context = text_of(Stub.got[0]) if Stub.got else ""
	check("It is memory, not a chip's register" in context and "SMPC SF:" not in context, "a wait on memory is said to be one", context)
	Stub.mode, Stub.got = "good", []
	run("sf", watch + ["--annotate", url, "--annotate-code", "--annotate-no-image"], "coded")
	context = text_of(Stub.got[0]) if Stub.got else ""
	check("Instructions around" in context and re.search(r" mov\.b @r\d+,r\d+", context) and isinstance(Stub.got[0][1]["messages"][1]["content"], str),
		"--annotate-code gives the instructions, --annotate-no-image no screen", context)
	for bad in ("http://example.com/", "http://127.0.0.1.example.com:80", "http://10.0.0.1:8090", "https://127.0.0.1",
			"http://user@127.0.0.1", "http://127.0.0.1@example.com"):
		done = subprocess.run([str(emulator), str(cue), "1", str(work / "sf.bin"), "--annotate", bad], capture_output=True,
			text=True, timeout=60)
		check(done.returncode == 2 and "this machine only" in done.stderr, f"refused: {bad}", done.stderr)

	# The MCP: the alerts tool, the note in it, and a breakpoint's stop.
	Stub.mode, Stub.got = "good", []
	mcp = subprocess.Popen([str(emulator), "--mcp", "--files", str(work), "--bios", str(work / "sf.bin"), "--alert-wait-frames", str(WAIT), "--annotate",
		url, "--alert-dump", str(work / "mcp-dumps")], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, encoding="utf-8")

	def call(name, arguments):
		mcp.stdin.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/call",
			"params": {"name": name, "arguments": arguments}}) + "\n")
		mcp.stdin.flush()
		result = json.loads(mcp.stdout.readline())["result"]
		check(not result.get("isError"), f"mcp: {name}", json.dumps(result))
		return result["content"][0]["text"]

	try:
		call("load", {"disc": str(cue)})
		call("run", {"frames": WAIT + 5})
		call("add_breakpoint", {"cpu": "master", "address": "00000202"})
		call("run", {"frames": 5})
		for _ in range(100):
			told = json.loads(call("alerts", {}))["alerts"]
			if len(told) == 2 and all("model_note" in a for a in told):
				break
			time.sleep(0.1)
		check([a["kind"] for a in told] == ["stuck-wait", "breakpoint"] and told[0]["chip"] == "SMPC"
			and told[0]["register"] == "SF" and "waits on a bit" in told[0]["model_note"],
			"mcp: the wait with its chip and register, the breakpoint and the notes", json.dumps(told))
		# A kind set to stop over the MCP ends a run and leaves the session paused at that frame.
		call("remove_point", {"id": 1})
		told = json.loads(call("alerts", {"kind": "stuck-wait", "mode": "stop"}))
		check(told["modes"]["stuck-wait"] == "stop" and told["modes"]["unknown-write"] == "log", "mcp: the modes", json.dumps(told))
		call("load", {"disc": str(cue)})
		state = json.loads(call("run", {"frames": WAIT + 20}))
		check(state["stop"]["kind"] == "alert" and state["frame"] == WAIT and not state["in_frame"], "mcp: stop ends the run", json.dumps(state))
		call("alerts", {"kind": "stuck-wait", "mode": "log"})
		lines = [line["text"] for line in json.loads(call("log", {}))["lines"]]
		check(any(line.startswith(f"chevoz f={WAIT}: alert 1, stuck-wait") for line in lines)
			and any(line.startswith("chevoz: alert 1 | ") for line in lines), "mcp: the log has the alert and the note", str(lines))
	finally:
		mcp.stdin.close()
		mcp.wait(timeout=60)
	# Saturn Explorer's log block.
	process, where, _, log = se_live.start(str(emulator), str(work), "se", str(work / "sf.bin"), str(cue), FRAMES, True, watch)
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
	se_live.finish(process, log, "se", str(work))
	check(sum(line.startswith(f"chevoz f={WAIT}: alert 1, stuck-wait") for line in seen) == 1,
		"Saturn Explorer's log block carries the alert", str(seen))
	server.shutdown()
	print(f"{len(failures)} failed")
	return 1 if failures else 0


if __name__ == "__main__":
	sys.exit(main())
