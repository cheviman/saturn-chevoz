#!/usr/bin/env python3
"""
Name:         netlink.py
Description:  chevoz_headless --cart netlink --modem-line (#355): this test is the PC program that answers the call,
              and a boot ROM written here is the program that dials it. The ROM powers the modem (SMPC 0x0A), sets the
              16550 at 115200 8N1, dials with ATDT, takes 577 bytes the peer sends at once, timing them with the FRT,
              sends 16 it gets echoed, escapes with +++ and hangs up; its receive interrupt (vector 0x5C) is taken once.
              The byte rate is 8N1 arithmetic on the line's rate, timed from the 17th of the peer's bytes: when the PC's
              bytes reach the modem is the host's time, and ones already there at the carrier wait behind the CONNECT
              line at the UART's rate. The lag is a lower bound of the times; the first byte's from the dial, since a byte
              may come less than the lag after the CONNECT line has been read. Controls: an empty
              slot, a modem with no line, a port nobody listens on, and a state taken in the call loaded with no line.
              --modem-call (#364): this test is the caller. A ROM sees RING and RI and answers with ATA; another sets
              S0 to 2 and sees RI fall between the two rings and the modem answer by itself; a third only listens, and
              a state taken while it rings goes on ringing with a caller there and stops with one that has hung up.
Version:      0.3.0
Created:      27-12-2026
Modified:     31-12-2026 (0.3.0: the incoming call, #364), 27-12-2026
Author:       Sebastian Toyos

Usage: netlink.py <chevoz_headless> <work folder>
"""

import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import threading

# mcp.py's assembler and disc folder, not written twice.
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "debug"))
import mcp  # noqa: E402

FRAMES = 600
SECONDS = 120
SAVE_FRAME = 6                       # in the middle of the peer's 577 bytes (0.2 s of line from the first frame)
# The ringing (netlink.h): 2 s on, 4 s off, from the modem's first look, 100 ms after its power is on, at NTSC's 60
# frames a second. A state at RING_SAVE is in the first burst; loaded and run to frame RING_LOAD, it reaches the
# second, at about frame 366, and not the third.
RING_SAVE, RING_LOAD = 60, 400
HELLO = b"HELLO, SATURN"              # the caller's bytes, sent while the call still rings
# The UART's eight registers, one every 4 bytes (netlink.h's sources), cache-through.
UART, STROBE = 0x25895001, 0x2582503D
IER, IIR, LCR, MCR, LSR, MSR, SCR = 0x04, 0x08, 0x0C, 0x10, 0x14, 0x18, 0x1C
SMPC_COMREG, SMPC_SF = 0x2010001F, 0x20100063
SCU_IMS, SCU_AIACK = 0x25FE00A0, 0x25FE00A8
FRT_TCR, FRT_FRC = 0xFFFFFE16, 0xFFFFFE12
VDP1_VRAM = 0x25C00000               # every byte received, in order, from its start
RESULTS_AT = 0x2000
RESULTS = VDP1_VRAM + RESULTS_AT     # longwords, by NAMES
NAMES = ("lsr", "scr", "dial", "connect", "msr", "first", "last", "echo_from", "echo_to", "msr_after", "irqs", "iir", "done", "from",
	"msr_ring", "msr_fall")
HANDLER_AT, CODE_AT = 0x300, 0x400
VECTOR = 0x5C
# FRT at phi/128, the machine booted at NTSC's 320-mode clock (SMPC manual): 26.8741 MHz.
TICKS_PER_S = 26874100 / 128
# The CONNECT line takes 1.5 ms of the UART at 115200, five bytes of the line at 28800: 16 are past it.
SKIP = 16                            # the peer's bytes read before the timed ones
BYTES = 560                          # intervals timed, between the 17th of the 577 bytes and the last
GREETING = bytes((i * 7 + 3) & 0xFF for i in range(SKIP + BYTES + 1))
ECHO = bytes(0x30 + i for i in range(16))

failures = []


def check(ok, what, detail=""):
	print(("ok   " if ok else "FAIL ") + what + ("" if ok or not detail else ": " + detail))
	if not ok:
		failures.append(what)


def slot(name):
	return RESULTS + 4 * NAMES.index(name)


def rom(incoming=None):
	"""The boot ROM: it dials, or with `incoming` it waits for the call that comes in and answers it with ATA ("ata"),
	leaves it to S0 ("s0") or only listens ("listen")."""
	def movb_at_r0(m, n):            # MOV.B Rm,@(R0,Rn)
		return 0x0004 | n << 8 | m << 4

	def movb_from_r0(m, n):          # MOV.B @(R0,Rm),Rn
		return 0x000C | n << 8 | m << 4

	def reg_write(offset, value):
		return [mcp.MOVI(offset, 0), mcp.MOVI(value, 1), movb_at_r0(1, 9)]

	def reg_read(offset):            # into R0, zero extended
		return [mcp.MOVI(offset, 0), movb_from_r0(9, 0), 0x600C]

	def keep(name):                  # MOV.L R0,@R1 at that result
		return [("lit", 1, slot(name)), mcp.MOVL(0, 1)]

	def call(name):
		return [("bsr", name), 0x0009]

	def say(label):
		return [("lit", 12, strings[label])] + call("puts")

	def lines(n):
		return [mcp.MOVI(n, 5)] + call("lines")

	def now(name):
		return call("frt") + keep(name)

	# The commands, after the code.
	texts = {"echo_off": b"ATE0\r", "guard": b"ATS12=5\r", "dial": b"ATW2DT5551234\r", "escape": b"+++", "hang": b"ATH0\r",
		"rings": b"ATS0=2\r", "answer": b"ATA\r"}
	strings, data = {}, b""
	strings_at = 0x1000
	for label, text in texts.items():
		strings[label] = strings_at + len(data)
		data += text + b"\0"

	main = [("lit", 9, UART), ("lit", 10, VDP1_VRAM),
		# NetLink on (SMPC 0x0A), waited on SF.
		("lit", 1, SMPC_SF), ("lit", 2, SMPC_COMREG), mcp.MOVI(1, 0), mcp.MOVB(0, 1), mcp.MOVI(0x0A, 0), mcp.MOVB(0, 2),
		("label", "smpc"), 0x6010, 0xC801, ("bf", "smpc")]
	main += reg_read(LSR) + keep("lsr") + [mcp.MOVI(LSR, 0), movb_from_r0(9, 0), 0xC820, ("bt", "end")]
	# DLAB, divisor 1 (115200), 8N1, FIFOs cleared and on with trigger 1, DTR RTS OUT2; the strobe.
	main += reg_write(LCR, 0x80) + reg_write(0, 1) + reg_write(IER, 0) + reg_write(LCR, 3) + reg_write(IIR, 7) + reg_write(MCR, 0x0B)
	main += [("lit", 1, STROBE), mcp.MOVI(0x7F, 0), mcp.MOVB(0, 1)]
	main += reg_write(SCR, 0x5A) + reg_read(SCR) + keep("scr")
	main += [("lit", 1, FRT_TCR), mcp.MOVI(2, 0), mcp.MOVB(0, 1)]
	main += say("echo_off") + lines(2) + say("guard") + lines(2)
	# +++, its OK, ATH0 and its OK, after 25,000 ticks of silence, past S12's 100 ms.
	hang_up = call("frt") + [0x6703, ("lit", 6, 25000), ("label", "silence")] + call("frt") + [0x3078, 0x600D, 0x3062, ("bf", "silence")]
	hang_up += say("escape") + lines(2) + say("hang") + lines(2) + reg_read(MSR) + keep("msr_after")
	hang_up += [mcp.MOVI(1, 0)] + keep("done")
	# The 16 bytes out and back.
	echo = [mcp.MOVI(ECHO[0], 4), mcp.MOVI(len(ECHO), 14), ("label", "out")] + call("putc") + [0x7401, 0x4E10, ("bf", "out")]
	echo += [mcp.MOVI(len(ECHO), 14), ("label", "back")] + call("getc") + [0x4E10, ("bf", "back")]
	# The call that comes in: RING's two line ends, and RI as the burst goes on.
	call_in = say("rings") + lines(2) if incoming == "s0" else []
	call_in += lines(2) + reg_read(MSR) + keep("msr_ring")
	if incoming == "listen":
		call_in += [("label", "hear")] + call("getc") + [("bra", "hear"), 0x0009]
	elif incoming:
		if incoming == "s0":
			# RI's fall (TERI), then the second RING.
			call_in += [("label", "fall")] + reg_read(MSR) + [0xC804, ("bt", "fall")] + keep("msr_fall") + lines(2)
		else:
			call_in += say("answer")
		call_in += lines(2) + reg_read(MSR) + keep("msr")
		call_in += [mcp.MOVI(len(HELLO), 14), ("label", "hello")] + call("getc") + [0x4E10, ("bf", "hello")]
		call_in += echo + hang_up
	# A-bus interrupts unmasked and acknowledged, SR at 0.
	dialled = [("lit", 1, SCU_IMS), ("lit", 0, 0x3FFF), mcp.MOVL(0, 1), ("lit", 1, SCU_AIACK), mcp.MOVI(1, 0), mcp.MOVL(0, 1),
		mcp.MOVI(0, 0), 0x400E]
	dialled += now("dial") + say("dial") + lines(2) + now("connect") + reg_read(MSR) + keep("msr")
	dialled += [mcp.MOVI(MSR, 0), movb_from_r0(9, 0), 0xC880, ("bt", "end")]
	dialled += reg_write(IER, 1) + call("getc") + now("first")
	dialled += [mcp.MOVI(SKIP, 14), ("label", "skip")] + call("getc") + [0x4E10, ("bf", "skip")] + now("from")
	dialled += [("lit", 14, BYTES), ("label", "data")] + call("getc") + [0x4E10, ("bf", "data")] + now("last")
	dialled += now("echo_from") + echo + now("echo_to") + hang_up
	main += call_in if incoming else dialled
	main += [("label", "end"), ("bra", "end"), 0x0009]
	# putc: R4 once the holding register is empty.
	main += [("label", "putc"), mcp.MOVI(LSR, 0), movb_from_r0(9, 0), 0xC820, ("bt", "putc"), mcp.MOVB(4, 9), 0x000B, 0x0009]
	# getc: the next byte, into R0 and VRAM.
	main += [("label", "getc"), mcp.MOVI(LSR, 0), movb_from_r0(9, 0), 0xC801, ("bt", "getc"), 0x6090, mcp.MOVB(0, 10),
		0x000B, 0x7A01]
	# puts: the text at R12 up to its 0.
	main += [("label", "puts"), 0x4F22, ("label", "next"), 0x64C4, 0x2448, ("bt", "said")] + call("putc") + [("bra", "next"), 0x0009,
		("label", "said"), 0x4F26, 0x000B, 0x0009]
	# lines: until R5 LFs have come.
	main += [("label", "lines"), 0x4F22, ("label", "line")] + call("getc") + [0x880A, ("bf", "line"), 0x4510, ("bf", "line"),
		0x4F26, 0x000B, 0x0009]
	# frt: FRC into R0 (H first).
	main += [("label", "frt"), ("lit", 1, FRT_FRC), 0x6214, 0x6010, 0x600C, 0x622C, 0x4218, 0x000B, 0x202B]

	# The receive interrupt: IIR kept, counted, IER 0, AIACK 1.
	handler = [0x2F06, 0x2F16, 0x2F26,
		("lit", 1, UART), mcp.MOVI(IIR, 0), movb_from_r0(1, 2), 0x622C, ("lit", 0, slot("iir")), mcp.MOVL(2, 0),
		("lit", 0, slot("irqs")), 0x6202, 0x7201, mcp.MOVL(2, 0),
		mcp.MOVI(IER, 0), mcp.MOVI(0, 2), movb_at_r0(2, 1),
		("lit", 0, SCU_AIACK), mcp.MOVI(1, 2), mcp.MOVL(2, 0),
		0x62F6, 0x61F6, 0x60F6, 0x002B, 0x0009]

	image = bytearray(mcp.ROM_BYTES)
	struct.pack_into(">II", image, 0, CODE_AT, mcp.RESET_SP)
	struct.pack_into(">I", image, VECTOR * 4, HANDLER_AT)
	for at, code in ((HANDLER_AT, handler), (CODE_AT, main)):
		body = mcp.assemble(at, code)
		assert not any(image[at:at + len(body)]) and at + len(body) <= (CODE_AT if at == HANDLER_AT else strings_at)
		image[at:at + len(body)] = body
	image[strings_at:strings_at + len(data)] = data
	return bytes(image)


class Caller(threading.Thread):
	"""The PC program that calls: it connects, sends HELLO at once, echoes the 16 bytes that come and keeps what comes
	until the modem hangs up."""

	def __init__(self, port, hang_up_at_once=False):
		super().__init__(daemon=True)
		self.link = socket.create_connection(("127.0.0.1", port), timeout=SECONDS)
		self.link.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
		self.got = b""
		self.closed = False
		if hang_up_at_once:
			self.link.close()
		else:
			self.link.sendall(HELLO)
			self.start()

	def run(self):
		try:
			echoed = False
			while True:
				more = self.link.recv(4096)
				if not more:
					self.closed = True
					return
				self.got += more
				if not echoed and len(self.got) >= len(ECHO):
					self.link.sendall(self.got[:len(ECHO)])
					echoed = True
		except OSError as e:
			print("caller: %s" % e)


class Peer(threading.Thread):
	"""The PC program that answers the call: it sends GREETING at once, echoes the next 16 bytes and keeps what comes
	until the modem hangs up."""

	def __init__(self):
		super().__init__(daemon=True)
		self.server = socket.socket()
		self.server.bind(("127.0.0.1", 0))
		self.server.listen(1)
		self.server.settimeout(SECONDS)
		self.port = self.server.getsockname()[1]
		self.got = b""
		self.closed = False
		self.start()

	def run(self):
		try:
			link, _ = self.server.accept()
			link.settimeout(SECONDS)
			link.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
			link.sendall(GREETING)
			echoed = False
			while True:
				more = link.recv(4096)
				if not more:
					self.closed = True
					return
				self.got += more
				if not echoed and len(self.got) >= len(ECHO):
					link.sendall(self.got[:len(ECHO)])
					echoed = True
		except OSError as e:
			print("peer: %s" % e)


def main():
	if len(sys.argv) != 3:
		print("usage: netlink.py <chevoz_headless> <work folder>")
		return 2
	binary, work = (os.path.abspath(p) for p in sys.argv[1:3])
	shutil.rmtree(work, ignore_errors=True)
	os.makedirs(work)
	bios = os.path.join(work, "modem-rom.bin")
	with open(bios, "wb") as f:
		f.write(rom())
	disc = os.path.join(work, "game.cd")
	mcp.disc_folder(disc)

	def run(name, *options, frames=FRAMES, cart="netlink", image=bios):
		dump = os.path.join(work, name)
		done = subprocess.run([binary, disc, str(frames), image, "--cart", cart, "--dump", dump] + list(options),
			stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace", timeout=SECONDS)
		return (done,) + results(dump, done.returncode)

	def results(dump, code):
		data, result = b"", dict.fromkeys(NAMES, 0)
		if code == 0:
			with open(os.path.join(dump, "vdp1-vram.bin"), "rb") as f:
				vram = f.read(RESULTS_AT + 4 * len(NAMES))
			result = dict(zip(NAMES, struct.unpack_from(">%dI" % len(NAMES), vram, RESULTS_AT)))
			data = vram[:RESULTS_AT].rstrip(b"\0")
		return data, result

	def called(name, image, *options, frames=FRAMES, hang_up_at_once=False):
		"""A run that is called: its exit code, the caller (None: no call could be made), the bytes, results and log."""
		dump = os.path.join(work, name)
		process = subprocess.Popen([binary, disc, str(frames), image, "--cart", "netlink", "--dump", dump,
			"--modem-call", "0"] + list(options), stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True, errors="replace")
		watchdog = threading.Timer(SECONDS, process.kill)
		watchdog.start()
		caller, log = None, ""
		for line in process.stderr:
			log += line
			found = re.search(r"modem: listening on 127\.0\.0\.1:(\d+)", line)
			if found:
				caller = Caller(int(found.group(1)), hang_up_at_once)
				break
		log += process.communicate()[1]
		watchdog.cancel()
		if caller and not hang_up_at_once:
			caller.join(SECONDS)
		data, result = results(dump, process.returncode)
		return process.returncode, caller, data, result, log[-300:]

	def since(result, a, b):
		return ((result[b] - result[a]) & 0xFFFF) / TICKS_PER_S

	said = b"ATE0\r\r\nOK\r\n" + b"\r\nOK\r\n"
	connected = said + b"\r\nCONNECT 28800\r\n"
	whole = connected + GREETING + ECHO + b"\r\nOK\r\n" + b"\r\nOK\r\n"
	for name, rate, lag, options in (("talk", 28800, 0, []), ("lag", 28800, 100, ["--modem-lag", "100"]),
			("slow", 19200, 0, ["--modem-rate", "19200"])):
		peer = Peer()
		done, data, r = run(name, "--modem-line", str(peer.port), *options)
		peer.join(SECONDS)
		check(done.returncode == 0 and r["done"] == 1, name + ": the program dials, talks and hangs up",
			"%s, %r, %s" % (r, data[-60:], done.stdout[-300:]))
		check(r["lsr"] == 0x60 and r["scr"] == 0x5A, name + ": the 16550 answers once powered, LSR 0x60", str(r))
		check(data == whole.replace(b"CONNECT 28800", b"CONNECT %d" % rate), name + ": the program reads the modem's answers, the peer's bytes and the echo",
			"%d bytes of %d, %r" % (len(data), len(whole), data[:80]))
		check(peer.got == ECHO + b"+++" and peer.closed, name + ": the peer gets the bytes in order and the hang up", repr(peer.got))
		check(r["msr"] & 0xB0 == 0xB0 and r["msr_after"] & 0x80 == 0, name + ": CTS, DSR and DCD in the call, no DCD after", str(r))
		check(r["irqs"] == 1 and r["iir"] == 0xC4, name + ": the receive interrupt comes by vector 0x5C", str(r))
		# 10 bit times a byte (8N1) at the line's rate, within 0.5 %.
		taken, wanted = since(r, "from", "last"), BYTES * 10 / rate
		check(abs(taken - wanted) <= 0.005 * wanted, "%s: %d bytes take %.4f s at %d bit/s" % (name, BYTES, wanted, rate),
			"%.4f s" % taken)
		times = (since(r, "dial", "connect"), since(r, "connect", "first"), since(r, "echo_from", "echo_to"))
		# The carrier after the dial's way there and back, the first byte one way more, the echo there and back. The
		# first byte counts from the dial: "connect" is taken 1.5 ms after the carrier, when the CONNECT line is read.
		late = (times[0], times[0] + times[1], times[2])
		low = (2 * lag / 1000, 3 * lag / 1000, 2 * lag / 1000 + 2 * len(ECHO) * 10 / rate * 0.5)
		check(all(t >= l for t, l in zip(late, low)), "%s: carrier, first byte and echo after %d ms of lag" % (name, lag), str(times))
		if not lag:
			check(times[0] < 0.01, name + ": with no lag the carrier comes within 10 ms of the dial", str(times))

	done, data, r = run("empty", cart="none", frames=10)
	check(done.returncode == 0 and r["lsr"] == 0 and r["done"] == 0 and data == b"",
		"control: with the slot empty the UART's addresses give what an empty slot gives", str(r))
	done, data, r = run("noline", frames=10)
	check(data == said + b"\r\nNO DIALTONE\r\n", "control: without --modem-line, NO DIALTONE", repr(data))
	spare = socket.socket()
	spare.bind(("127.0.0.1", 0))         # bound and not listening: nobody answers there
	done, data, r = run("nobody", "--modem-line", str(spare.getsockname()[1]), frames=300)
	spare.close()
	check(data == said + b"\r\nNO CARRIER\r\n", "control: a port nobody listens on, NO CARRIER", repr(data))
	done, _, _ = run("refused", "--modem-line", "1", frames=1, cart="ram-4m")
	check(done.returncode == 2 and "--modem-line" in done.stdout, "a slot with no modem is refused", done.stdout[-300:])

	state = os.path.join(work, "call.state")
	peer = Peer()
	done, data, r = run("save", "--modem-line", str(peer.port), "--save-state", "%d:%s" % (SAVE_FRAME, state), frames=SAVE_FRAME)
	check(done.returncode == 0 and os.path.exists(state) and len(connected) < len(data) < len(connected) + len(GREETING),
		"a state is taken in the middle of the call", "%d bytes, %s" % (len(data), done.stdout[-300:]))
	done, loaded, r = run("load", "--load-state", state, frames=60)
	check(done.returncode == 0 and loaded.startswith(data) and b"\r\nNO CARRIER\r\n" in loaded,
		"loaded with no line, the call is dropped: NO CARRIER", "%r, %s" % (loaded[-60:], done.stdout[-300:]))

	# The call that comes in (#364).
	images = {}
	for name in ("ata", "s0", "listen"):
		images[name] = os.path.join(work, "modem-rom-%s.bin" % name)
		with open(images[name], "wb") as f:
			f.write(rom(name))
	rang = said + b"\r\nRING\r\n"
	answered = b"\r\nCONNECT 115200\r\n" + HELLO + ECHO + b"\r\nOK\r\n" + b"\r\nOK\r\n"
	for name, wanted, how in (("ata", rang + answered, "ATA"),
			("s0", said + b"\r\nOK\r\n" + b"\r\nRING\r\n" + b"\r\nRING\r\n" + answered, "S0 at the second ring")):
		code, caller, data, r, log = called(name, images[name])
		check(code == 0 and r["done"] == 1 and data == wanted, "%s: RING, answered by %s, and the call goes both ways" % (name, how),
			"%r, %r, %s" % (r, data, log))
		check(caller is not None and caller.got == ECHO + b"+++" and caller.closed,
			name + ": the caller gets the bytes and the hang up", repr(caller and caller.got))
		check(r["msr_ring"] & 0xC0 == 0x40 and r["msr"] & 0xC0 == 0x80 and r["msr_after"] & 0xC0 == 0,
			name + ": RI while it rings, DCD in the call, neither after", str(r))
		if name == "s0":
			check(r["msr_fall"] & 0x44 == 0x04, "s0: RI falls between the rings and sets TERI", str(r))

	done, data, r = run("uncalled", frames=60, image=images["ata"])
	check(done.returncode == 0 and data == said and r["msr_ring"] == 0, "control: without --modem-call nothing rings", repr(data))

	ringing = os.path.join(work, "ringing.state")
	code, caller, data, r, log = called("ring-save", images["listen"], "--save-state", "%d:%s" % (RING_SAVE, ringing),
		frames=RING_SAVE)
	check(code == 0 and os.path.exists(ringing) and data == rang, "a state is taken while the call rings", "%r, %s" % (data, log))
	code, caller, data, r, log = called("ring-load", images["listen"], "--load-state", ringing, frames=RING_LOAD)
	check(code == 0 and data == rang + b"\r\nRING\r\n", "loaded with a caller there, it goes on ringing", "%r, %s" % (data, log))
	code, caller, data, r, log = called("ring-drop", images["listen"], "--load-state", ringing, frames=RING_LOAD,
		hang_up_at_once=True)
	check(code == 0 and data == rang, "the caller hung up: it rings no more", "%r, %s" % (data, log))

	if failures:
		print("%d failed" % len(failures))
		return 1
	print("all passed")
	return 0


if __name__ == "__main__":
	sys.exit(main())
