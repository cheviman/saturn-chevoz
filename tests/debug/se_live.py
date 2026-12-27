"""
 *    Name:         se_live.py
 *    Description:  #34's measure: chevoz_headless --se-live driven by a client of our own that speaks Saturn Explorer's live
 *                  protocol (v25, SeLiveProtocol.h at tag v1.4 of NoahSteam/RomHackingTools), on the synthetic ROM.
 *                  The main control: the frames of a run with a client attached and polling, and of a run stepped a
 *                  frame at a time with a snapshot at each, are the frames of the run with no client, which are the
 *                  plain headless's --frame-hashes. The sections, turned back to the hardware's order, are --dump's
 *                  and --trace's bytes of the same frame. Then the verbs: breakpoints, an instruction step, a
 *                  watchpoint, a tracepoint, pokes, input, and payloads past their ceilings, with the stream kept in
 *                  step; and the control that the comparison sees a change: a poke makes the state hash part from the
 *                  run without it from that frame on. Last, INP's pad lands in the SMPC's port as the MCP face's
 *                  input does, whose bytes mcp.py checks against the cable's bit order.
 *    Version:      0.3.0
 *    Created:      21-12-2026
 *    Modified:     26-12-2026 (0.3.0: #320, the CD block; 0.2.0: #319, the SCSP block), 21-12-2026 (0.1.1: INP's pad against the MCP face's input)
 *    Author:       Sebastian Toyos
"""

import argparse
import json
import os
import socket
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mcp

check = mcp.check

VERSION = 25
MAGIC = b"SEXP"
# The ten sections, in the reply's order, and the lengths this tap serves (SeLiveProtocol.h's canonical sizes).
SECTIONS = ["vdp1_vram", "vdp2_vram", "cram", "vdp2_struct", "vdp1_regs", "wram_low", "wram_high", "vdp1_fb", "control", "sh2"]
LENGTHS = [0x80000, 0x80000, 0x1000, 288, 0x18, 0x100000, 0x100000, 0x40000, 56, 184]
EVENT_BYTES, CALLFRAME_BYTES, KEYMAP_BYTES, LOG_LINE_BYTES = 104, 28, 2 * 13 * 4, 96
SOUND_RAM_BYTES, SCSP_BLOCK_BYTES, CD_BLOCK_BYTES, STATE_HEADER_BYTES, SLOT_BYTES = 0x80000, 1152, 16, 20, 12
STOP_NONE, STOP_EXEC_BP, STOP_STEP = 0, 1, 2
CAPS = 2 | 8 | 16 | 32 | 64          # frame gate, execution breakpoints, watchpoints, instruction steps, tracepoints
BP_ENABLED, BP_SLAVE = 8, 4
TP_ENABLED, TP_ONCE = 1, 4
PAD_A, PAD_R, PAD_START = 0x0010, 0x0800, 0x1000

# Yabause 0.9.15's Vdp2 struct, as Saturn Explorer's client reads it back (Drivers/Common/src/SaturnStateShared.cpp at
# v1.4, kVdp2RegStructOffset): spot points of its table, checked against the whole mapping the tap uses.
VDP2_SPOTS = {0x000: 0x000, 0x00A: 0x00A, 0x00E: 0x00C, 0x074: 0x072, 0x076: 0x074, 0x078: 0x07A, 0x07A: 0x078,
	0x07C: 0x07E, 0x080: 0x080, 0x088: 0x08A, 0x09A: 0x09A, 0x09C: 0x09E, 0x0A0: 0x0A2, 0x0A2: 0x0A0, 0x0AC: 0x0AC,
	0x0BC: 0x0BE, 0x0D8: 0x0DA, 0x0DE: 0x0DC, 0x0FC: 0x0FC, 0x100: 0x0FE, 0x11E: 0x11C}
VDP2_LONGS = (0x078, 0x07C, 0x088, 0x08C, 0x09C, 0x0A0, 0x0A4, 0x0A8, 0x0BC, 0x0D8, 0x0DC)


def vdp2_offset(hw):
	"""Where the client finds the register at hardware offset hw in the struct; None for the two reserved words."""
	if hw in (0x00C, 0x0FE):
		return None
	at = hw - 2 if (0x00C < hw < 0x078) or hw > 0x0FE else hw
	for first in VDP2_LONGS:
		if hw == first:
			return at + 2
		if hw == first + 2:
			return at - 2
	return at


def endpoint(tag):
	if os.name == "nt":
		return r"\\.\pipe\chevoz-se-live-%d-%s" % (os.getpid(), tag)
	return os.path.join(tempfile.gettempdir(), "chevoz-se-%d-%s.sock" % (os.getpid(), tag))


class Live:
	"""A client of the live protocol: one request, one snapshot."""

	def __init__(self, where, seconds=60):
		deadline = time.time() + seconds
		while True:
			try:
				if os.name == "nt":
					self.f = open(where, "r+b", buffering=0)
					self.sock = None
				else:
					self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
					self.sock.connect(where)
				return
			except OSError:
				if time.time() > deadline:
					raise
				time.sleep(0.05)

	def close(self):
		if self.sock:
			self.sock.close()
		else:
			self.f.close()

	def send(self, data):
		if self.sock:
			self.sock.sendall(data)
		else:
			self.f.write(data)

	def read(self, n):
		out = bytearray()
		while len(out) < n:
			got = self.sock.recv(n - len(out)) if self.sock else self.f.read(n - len(out))
			if not got:
				raise EOFError("the server closed the stream")
			out += got
		return bytes(out)

	def u32(self):
		return struct.unpack("<I", self.read(4))[0]

	def request(self, verb, arg=0, payload=b""):
		assert len(verb) == 3
		self.send(verb.encode() + b"\n" + struct.pack("<I", arg & 0xFFFFFFFF) + payload)
		return self.reply()

	def reply(self):
		head = self.read(8)
		if head[:4] != MAGIC:
			raise mcp.Failure("a reply that doesn't start with SEXP: %r" % head[:4])
		version = struct.unpack("<I", head[4:])[0]
		if version != VERSION:
			raise mcp.Failure("the reply's version is %d" % version)
		lengths = struct.unpack("<10I", self.read(40))
		r = {"lengths": lengths}
		for name, n in zip(SECTIONS, lengths):
			r[name] = self.read(n)
		events = self.u32()
		if events > 64:
			raise mcp.Failure("%d events in one reply" % events)
		r["events"] = [struct.unpack("<26I", self.read(EVENT_BYTES)) for _ in range(events)]
		r["callstacks"] = []
		for _ in range(2):
			n = self.u32()
			r["callstacks"].append(self.read(n * CALLFRAME_BYTES))
		r["keymap"] = struct.unpack("<26i", self.read(KEYMAP_BYTES))
		lines = self.u32()
		if lines > 32:
			raise mcp.Failure("%d log lines in one reply" % lines)
		r["log"] = [self.read(LOG_LINE_BYTES).split(b"\0")[0].decode("utf-8", "replace") for _ in range(lines)]
		n = self.u32()
		if n not in (0, SOUND_RAM_BYTES):
			raise mcp.Failure("sound RAM block of %d bytes" % n)
		r["sound"] = self.read(n)
		n = self.u32()
		if n not in (0, SCSP_BLOCK_BYTES):
			raise mcp.Failure("SCSP block of %d bytes" % n)
		r["scsp"] = self.read(n)
		# v14's records, 36 bytes a slot: key on, sounding, segment, format, loop, octave, TL, DISDL, DIPAN, EFSDL,
		# EFPAN, AR, D1R, D2R, RR, DL, then level and FNS (u16), SA, LSA, LEA and position (u32).
		r["slots"] = [struct.unpack("<5Bb10B2H4I", r["scsp"][at:at + 36]) for at in range(0, n, 36)]
		n = self.u32()
		if n not in (0, CD_BLOCK_BYTES):
			raise mcp.Failure("CD block of %d bytes" % n)
		r["cd"] = self.read(n)
		for _ in range(self.u32()):
			h = self.read(STATE_HEADER_BYTES)
			self.read(struct.unpack("<I", h[12:16])[0])
		n = self.u32()
		if n not in (0, 10):
			raise mcp.Failure("%d save slots" % n)
		self.read(n * SLOT_BYTES)
		c = r["control"]
		(r["paused"], frame_lo, frame_hi, r["reason"], r["cpu"], r["pc"], r["restore_done"], r["restore_failed"],
			r["latest"], r["step_pending"], r["seq"], r["pokes_applied"], r["pokes_dropped"], r["caps"]) = struct.unpack("<14I", c)
		r["frame"] = frame_lo | frame_hi << 32
		r["master"] = struct.unpack("<23I", r["sh2"][:92])     # R0-R15, SR, GBR, VBR, MACH, MACL, PR, PC
		r["slave"] = struct.unpack("<23I", r["sh2"][92:])
		return r


def swapped(data, width):
	"""Each entry's bytes reversed: Yabause's host order back to the Saturn's."""
	out = bytearray(data)
	for i in range(0, len(out) - width + 1, width):
		out[i:i + width] = out[i:i + width][::-1]
	return bytes(out)


def hardware(r):
	"""The reply's memories turned back to the bus's byte order, as Saturn Explorer's client does."""
	struct_ = r["vdp2_struct"]
	regs = bytearray(0x120)
	for hw in range(0, 0x120, 2):
		at = vdp2_offset(hw)
		if at is not None:
			regs[hw], regs[hw + 1] = struct_[at + 1], struct_[at]
	crmd = (regs[0x0E] << 8 | regs[0x0F]) >> 12 & 3
	return {"vdp1-vram.bin": r["vdp1_vram"], "vdp2-vram.bin": r["vdp2_vram"],
		"cram.bin": swapped(r["cram"], 4 if crmd == 2 else 2), "sound-ram.bin": r["sound"],
		"vdp2-regs.bin": bytes(regs), "wl": swapped(r["wram_low"], 2), "wh": swapped(r["wram_high"], 2)}


def start(headless, work, tag, bios, disc, frames, paused, options=()):
	where = endpoint(tag)
	hashes = os.path.join(work, tag + "-hashes.txt")
	arguments = [headless, "--se-live", where, "--bios", bios, "--disc", disc, "--frames", str(frames), "--max-speed",
		"--frame-hashes", hashes] + (["--paused"] if paused else []) + list(options)
	log = open(os.path.join(work, tag + ".log"), "wb")
	process = subprocess.Popen(arguments, stdout=log, stderr=subprocess.STDOUT)
	return process, where, hashes, log


def finish(process, log, tag, work):
	code = process.wait(timeout=600)
	log.close()
	text = open(os.path.join(work, tag + ".log"), "rb").read().decode("utf-8", "replace")
	check(code == 0 and "SE-LIVE: end frame" in text, "the server of run %s ends after its frames" % tag, "exit %d: %s" % (code, text[-400:]))
	return text


def lines_of(path):
	out = {}
	for line in open(path, "rb").read().decode().split("\n"):
		parts = line.split()
		if len(parts) == 4:
			out[int(parts[0])] = (parts[1].lower(), parts[2], parts[3].lower())
	return out


def until(c, condition, what, seconds=60):
	deadline = time.time() + seconds
	while True:
		r = c.request("GET")
		if condition(r):
			return r
		if time.time() > deadline:
			raise mcp.Failure(what + ": not within %d s (frame %d, paused %d, reason %d)" % (seconds, r["frame"], r["paused"], r["reason"]))


def step_to(c, frame):
	"""STP 1 until the machine stands at the end of that frame; a GET after each sees the step ran."""
	r = c.request("GET")
	while r["frame"] < frame:
		s = c.request("STP", 1)
		if s["step_pending"] != 1:
			raise mcp.Failure("STP 1's reply has %d frames pending" % s["step_pending"])
		r = c.request("GET")
		if not (r["paused"] and r["step_pending"] == 0 and r["frame"] == s["frame"] + 1):
			raise mcp.Failure("a frame step from %d gives %d (paused %d, pending %d)" % (s["frame"], r["frame"], r["paused"], r["step_pending"]))
	return r


def run(options):
	headless = options.headless
	work = os.path.abspath(options.work)
	os.makedirs(work, exist_ok=True)
	bios = os.path.join(work, "count-rom.bin")
	with open(bios, "wb") as f:
		f.write(mcp.boot_rom())
	disc = os.path.join(work, "empty.cd")
	mcp.disc_folder(disc)
	n = options.frames
	at = n // 2

	# The tap's struct map against the client's table.
	check(all(vdp2_offset(hw) == so for hw, so in VDP2_SPOTS.items()), "the VDP2 struct map meets the client's table's spot points")
	offsets = [vdp2_offset(hw) for hw in range(0, 0x120, 2) if vdp2_offset(hw) is not None]
	check(len(set(offsets)) == 142 and max(offsets) + 2 <= 288 and min(offsets) >= 0, "and is one-to-one inside the 288 bytes")

	# 1. The plain headless's pictures, the reference.
	reference = os.path.join(work, "reference.txt")
	with open(os.path.join(work, "reference.log"), "wb") as log:
		subprocess.run([headless, disc, str(n), bios, "--frame-hashes", reference], stdout=log, stderr=subprocess.STDOUT, check=True)
	ref = {}
	for line in open(reference, "rb").read().decode().split("\n"):
		parts = line.split()
		if len(parts) == 3:
			ref[int(parts[0])] = parts[1].lower()

	# 2. Served, with no client: its pictures are the reference's.
	p, _, hashes_a, log = start(headless, work, "a", bios, disc, n, False)
	finish(p, log, "a", work)
	a = lines_of(hashes_a)
	check(len(a) == n and all(a[f][0] == ref.get(f) for f in a), "served with no client, the %d frames are the plain headless's pictures" % n,
		"%d lines; first apart %s" % (len(a), next((f for f in sorted(a) if a[f][0] != ref.get(f)), None)))

	# 3. Served, with a client polling all the time: every frame's picture and state is the run's with no client.
	p, where, hashes_b, log = start(headless, work, "b", bios, disc, n, True)
	c = Live(where)
	first = c.request("GET")
	check(first["paused"] == 1 and first["frame"] == 0 and list(first["lengths"]) == LENGTHS, "held at frame 0, every section served whole",
		"%s %s" % (first["frame"], first["lengths"]))
	check(len(first["slots"]) == 32 and all(s[1] == 0 and s[2] == 3 and s[16] == 0x3FF and s[21] == 0 for s in first["slots"]),
		"the SCSP block's 32 slots, all off at power on (#319)")
	check(first["caps"] == CAPS and first["seq"] == 0 and first["keymap"] == tuple([-1] * 26), "capabilities, no halt yet, no keyboard bound")
	check(any("protocol v25" in line for line in first["log"]), "the log block says what is served", str(first["log"]))
	c.request("RUN")
	seen, polls = set(), 0
	try:
		while True:
			seen.add(c.request("GET")["frame"])
			polls += 1
	except (EOFError, OSError):
		pass
	c.close()
	finish(p, log, "b", work)
	b = lines_of(hashes_b)
	check(len(seen) >= 10, "the client saw the frames go by", "%d polls, %d frames" % (polls, len(seen)))
	check(b == a, "with a client polling (%d snapshots over %d frames), every frame's picture and state is the run's without it" % (polls, len(seen)),
		"first apart %s" % next((f for f in sorted(a) if a.get(f) != b.get(f)), None))

	# 4. Stepped a frame at a time, a snapshot at each; then the verbs.
	memories, _ = mcp.reference(headless, disc, bios, at, os.path.join(work, "at-%d" % at))
	p, where, hashes_c, log = start(headless, work, "c", bios, disc, n, True)
	c = Live(where)
	r = step_to(c, at)
	check(r["frame"] == at, "%d frame steps, each answered with its frame" % at)
	mine = hardware(r)
	# Backup RAM is no section of the protocol's; of VDP2's registers it carries 000H-11FH but the two reserved words.
	def served(name, data):
		if name != "vdp2-regs.bin":
			return data
		out = bytearray(data[:0x120])
		out[0x00C:0x00E] = out[0x0FE:0x100] = b"\0\0"
		return bytes(out)
	compared = [(name, served(name, data)) for name, address, data in memories if name in mine]
	apart = [name for name, data in compared if mcp.without_computed(name, mine[name]) != mcp.without_computed(name, data)]
	check(len(compared) == 7 and not apart, "every section at frame %d is --dump's and --trace's, in the hardware's order (%s)" %
		(at, ", ".join(name for name, _ in compared)), ", ".join(apart))
	# v15 (#320): the drive's record, FADs then SeTypes.h's status; this ROM plays nothing, so no range, and the drive
	# is still starting (seek) or paused.
	cd = struct.unpack("<3IB3x", r["cd"]) if len(r["cd"]) == CD_BLOCK_BYTES else None
	check(cd is not None and cd[0] >= 150 and cd[1:3] == (0, 0) and cd[3] in (1, 4),
		"the CD block's record: no play range, seek or pause (#320)", str(cd))
	regs_ok = mcp.CODE_AT <= r["master"][22] < 2 * mcp.CODE_AT and r["master"][0] > 0
	check(regs_ok, "the master's PC (the SH-2 section's last word) is in the counting loop", "%08X" % r["master"][22])

	# A tracepoint that fires once, on the slave's loop: its event carries the slave's registers there.
	desc = struct.pack("<4I", 7, 1, mcp.SLAVE_LOOP, TP_ENABLED | TP_ONCE)
	c.request("TRC", 1, desc)
	r = step_to(c, at + 1)
	events = r["events"]
	check(len(events) == 1 and events[0][0] == 7 and events[0][1] == 1 and events[0][3 + 16] == mcp.SLAVE_LOOP,
		"a fire-once tracepoint gives one event, the slave's, its PC the loop's", str([e[:3] + (hex(e[19]),) for e in events]))
	c.request("TRC", 0)

	# An execution breakpoint on the master's loop halts it there; an instruction step moves it on.
	seq = r["seq"]
	c.request("BKP", 1, struct.pack("<3I", mcp.MASTER_LOOP, 2, BP_ENABLED))
	c.request("RUN")
	r = until(c, lambda r: r["paused"], "the breakpoint halts")
	check(r["reason"] == STOP_EXEC_BP and r["cpu"] == 0 and r["pc"] == mcp.MASTER_LOOP and r["master"][22] == mcp.MASTER_LOOP and r["seq"] == seq + 1,
		"an execution breakpoint halts the master at it, with its registers and the next stop number",
		"reason %d cpu %d pc %08X/%08X seq %d" % (r["reason"], r["cpu"], r["pc"], r["master"][22], r["seq"]))
	r = c.request("IST", 1)
	check(r["reason"] == STOP_STEP and r["pc"] == mcp.MASTER_LOOP + 2 and r["master"][22] == mcp.MASTER_LOOP + 2 and r["seq"] == seq + 2,
		"IST 1 runs the master's ADD and halts after it", "reason %d pc %08X seq %d" % (r["reason"], r["pc"], r["seq"]))
	c.request("BKP", 0)
	# A watchpoint on the slave's count halts the slave after its store.
	c.request("BKP", 1, struct.pack("<3I", mcp.SLAVE_COUNT, 4, 2 | BP_SLAVE | BP_ENABLED))
	c.request("RUN")
	r = until(c, lambda r: r["paused"], "the watchpoint halts")
	check(r["reason"] == STOP_EXEC_BP and r["cpu"] == 1 and r["seq"] == seq + 3, "a write watchpoint halts the slave",
		"reason %d cpu %d seq %d" % (r["reason"], r["cpu"], r["seq"]))
	c.request("BKP", 0)
	r = c.request("RUN")
	check(r["reason"] == STOP_NONE and r["seq"] == seq + 3, "RUN clears the stop and keeps its number")
	r = c.request("PAU")
	r = until(c, lambda r: r["paused"], "PAU pauses")
	frame = r["frame"] + 1
	r = step_to(c, frame)

	# Payloads past their ceilings and refused verbs keep the stream in step.
	r = c.request("BKP", 2000, bytes(2000 * 12))
	r = c.request("LST", 100, bytes(100))
	check(r["restore_failed"] == 1, "LST is refused and counted")
	r = c.request("WRS", 2, struct.pack("<I", 0x60000) + b"\x12\x34")
	check(r["sound"][0x60000:0x60002] == b"\x12\x34", "WRS writes sound RAM")
	r = c.request("INP", (0 << 16) | PAD_A | PAD_START)
	r = c.request("GET")
	check(r["frame"] == frame and r["paused"] == 1, "after payloads past their ceilings and refused verbs, the stream is in step")

	# The control: a poke into work RAM high reads back, and the state from the next frame on parts from the run
	# without it. (The sound poke and the pad above part it already: the comparison is with frame - 1 and before.)
	r = c.request("WRM", 4, struct.pack("<I", 0x06040000) + b"SEXP")
	check(swapped(r["wram_high"], 2)[0x40000:0x40004] == b"SEXP" and r["pokes_applied"] == 2, "WRM writes work RAM high and reads back")
	r = c.request("WRM", 2, struct.pack("<I", 0x00000100) + b"\xFF\xFF")
	check(r["pokes_dropped"] == 1 and r["pokes_applied"] == 2, "a poke into the BIOS is dropped and counted")
	c.request("RUN")
	try:
		while True:
			c.request("GET")
	except (EOFError, OSError):
		pass
	c.close()
	finish(p, log, "c", work)
	got = lines_of(hashes_c)
	same = [f for f in sorted(got) if f <= frame]
	check(len(same) == frame and all(got[f] == a[f] for f in same),
		"stepped a frame at a time, halted, traced and stepped by instruction, frames 1..%d are the run's without a client" % frame,
		"first apart %s" % next((f for f in same if got[f] != a[f]), None))
	check(got.get(frame + 1, (None, None, None))[2] != a[frame + 1][2], "control: after the pokes, frame %d's state is not the run's without them" % (frame + 1))

	# 5. The pad. A, Start and R pressed on port 1 at frame n/2, through INP, must give the states the MCP face's input
	# gives (its bytes, F3 and 7F, are the cable's: A and Start clear bits 2 and 3 of the first byte, R bit 7 of the
	# second; ST-169-R1's SATURN pad format), and not the states of the run with no pad.
	half = n // 2
	client = mcp.Client(headless, os.path.join(work, "mcp-pad.log"))
	try:
		client.data("load", {"bios": bios, "disc": disc})
		client.data("run", {"frames": half})
		answer = client.data("input", {"port": 1, "pressed": ["A", "start", "r"]})
		check(answer["a"] == "F3" and answer["b"] == "7F", "the MCP face's pad: A, Start and R", json.dumps(answer))
		through = client.data("run", {"frames": n - half, "hashes": True})["hashes"]
	finally:
		client.close()
	wanted = {int(h["frame"]): int(h["state"], 16) for h in through}
	p, where, hashes_d, log = start(headless, work, "d", bios, disc, n, True)
	c = Live(where)
	step_to(c, half)
	c.request("INP", (0 << 16) | PAD_A | PAD_START | PAD_R)
	c.request("RUN")
	try:
		while True:
			c.request("GET")
	except (EOFError, OSError):
		pass
	c.close()
	finish(p, log, "d", work)
	d = lines_of(hashes_d)
	check(len(wanted) == n - half and all(f in d and int(d[f][2], 16) == s for f, s in wanted.items()),
		"INP's pad at frame %d: frames %d..%d have the states of the MCP face's input" % (half, half + 1, n),
		"first apart %s" % next((f for f in sorted(wanted) if f not in d or int(d[f][2], 16) != wanted[f]), None))
	check(int(d[n][2], 16) != int(a[n][2], 16), "control: and not the run's with no pad")
	print("se_live: %d frames, %d snapshots polled" % (n, polls))


def main():
	parser = argparse.ArgumentParser()
	parser.add_argument("headless")
	parser.add_argument("work")
	parser.add_argument("--frames", type=int, default=120)
	options = parser.parse_args()
	try:
		run(options)
	except mcp.Failure as e:
		print("FAIL " + str(e))
		return 1
	print("se_live: all checks passed")
	return 0


if __name__ == "__main__":
	sys.exit(main())
