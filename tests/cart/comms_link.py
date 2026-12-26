#!/usr/bin/env python3
"""
Name:         comms_link.py
Description:  chevoz_headless --comms-link (#317): a PC program, this one, talks to a boot ROM written here over the
              Action Replay's Comms Link. The ROM does libjanus's arp_byte_xchg's three accesses (wait for STATUS's
              bit 0, read INPUT, write OUTPUT) with a known sequence; it keeps what it received in VDP1 VRAM. The PC
              sends half of its bytes at once, which must arrive one a handshake with none written over, and half one at
              a time after each answer. Controls: a PC side that sends nothing, and a run without the option, leave the
              program waiting on STATUS, which reads 0xFE. The flags are Charles MacDonald's notes'.
Version:      0.1.0
Created:      26-12-2026
Modified:     26-12-2026
Author:       Sebastian Toyos

Usage: comms_link.py <chevoz_headless> <work folder>
"""

import os
import re
import shutil
import socket
import struct
import subprocess
import sys

# mcp.py's assembler and disc folder, not written twice.
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "debug"))
import mcp  # noqa: E402

# Enough frames for the answers awaited one at a time to come while the program waits, on a loaded machine.
FRAMES = 600
ANSWER_SECONDS = 120
# MacDonald's notes: OUTPUT, STATUS, INPUT, cache-through; VDP1 VRAM (SCU User's Manual, Figure 1.3, p. 4).
OUTPUT, STATUS, INPUT = 0x22080001, 0x22100001, 0x22180001
VDP1_VRAM = 0x25C00000
STATUS_AT = 0x100                    # where in VRAM the program keeps the last STATUS it read
COUNT = 32
# Every byte value class in it: 0, 0xFF and both halves, none repeated, the two directions different.
TO_SATURN = bytes([0x00, 0xFF, 0x49, 0x4E]) + bytes((0x11 + i * 5) & 0xFF for i in range(COUNT - 4))
FROM_SATURN = bytes(0xA0 + i for i in range(COUNT))

failures = []


def check(ok, what, detail=""):
	print(("ok   " if ok else "FAIL ") + what + ("" if ok or not detail else ": " + detail))
	if not ok:
		failures.append(what)


def link_rom():
	"""COUNT times: wait on STATUS, read INPUT, write the next byte of FROM_SATURN to OUTPUT, keep what was read."""
	code = [("lit", 1, STATUS), ("lit", 2, INPUT), ("lit", 3, OUTPUT), ("lit", 4, VDP1_VRAM),
		("lit", 7, VDP1_VRAM + STATUS_AT), ("lit", 5, COUNT), ("lit", 6, FROM_SATURN[0]),
		("label", "wait"),
		0x6010, mcp.MOVB(0, 7), 0xC801, ("bt", "wait"),   # MOV.B @R1,R0; MOV.B R0,@R7; TST #1,R0; BT wait
		0x6020,                                           # MOV.B @R2,R0
		mcp.MOVB(6, 3), mcp.MOVB(0, 4),                   # MOV.B R6,@R3; MOV.B R0,@R4
		0x7401, 0x7601, 0x4510, ("bf", "wait"),           # ADD #1,R4; ADD #1,R6; DT R5; BF wait
		0xAFFE, 0x0009]                                   # BRA itself; NOP
	rom = bytearray(mcp.ROM_BYTES)
	struct.pack_into(">II", rom, 0, mcp.CODE_AT, mcp.RESET_SP)
	body = mcp.assemble(mcp.CODE_AT, code)
	rom[mcp.CODE_AT:mcp.CODE_AT + len(body)] = body
	return bytes(rom)


def receive(link, n):
	data = b""
	while len(data) < n:
		more = link.recv(n - len(data))
		if not more:
			break
		data += more
	return data


def main():
	if len(sys.argv) != 3:
		print("usage: comms_link.py <chevoz_headless> <work folder>")
		return 2
	binary, work = (os.path.abspath(p) for p in sys.argv[1:3])
	shutil.rmtree(work, ignore_errors=True)
	os.makedirs(work)
	bios = os.path.join(work, "link-rom.bin")
	with open(bios, "wb") as f:
		f.write(link_rom())
	disc = os.path.join(work, "game.cd")
	mcp.disc_folder(disc)

	def vram(dump):
		with open(os.path.join(dump, "vdp1-vram.bin"), "rb") as f:
			data = f.read(STATUS_AT + 1)
		return data[:COUNT], data[STATUS_AT]

	def start(name, *options, frames=FRAMES, cart="ar"):
		dump = os.path.join(work, name)
		return dump, subprocess.Popen([binary, disc, str(frames), bios, "--cart", cart, "--dump", dump] + list(options),
			stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True, errors="replace")

	def connect(run):
		for line in run.stderr:
			found = re.search(r"comms link: listening on 127\.0\.0\.1:(\d+)", line)
			if found:
				link = socket.create_connection(("127.0.0.1", int(found.group(1))), timeout=ANSWER_SECONDS)
				link.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
				return link
		return None

	dump, run = start("talk", "--comms-link", "0")
	link = connect(run)
	answers = b""
	if link:
		half = COUNT // 2
		try:
			link.sendall(TO_SATURN[:half])
			answers = receive(link, half)
			for byte in TO_SATURN[half:]:
				link.sendall(bytes([byte]))
				answers += receive(link, 1)
		except OSError as e:
			print("link: %s" % e)
	_, log = run.communicate(timeout=ANSWER_SECONDS)
	if link:
		link.close()
	check(link is not None and run.returncode == 0, "the headless listens on 127.0.0.1 and runs", log[-300:])
	check(answers == FROM_SATURN, "the PC receives the Saturn's writes of OUTPUT in order", answers.hex())
	read = vram(dump)[0] if run.returncode == 0 else b""
	check(read == TO_SATURN, "the Saturn reads the PC's bytes at INPUT, one a handshake", read.hex())

	dump, run = start("silent", "--comms-link", "0", frames=3)
	link = connect(run)
	run.communicate(timeout=ANSWER_SECONDS)
	got = b""
	if link:
		got = receive(link, 1)         # the headless is gone: nothing but the end of the stream
		link.close()
	read, status = vram(dump) if run.returncode == 0 else (b"", 0)
	check(got == b"" and read == bytes(COUNT) and status == 0xFE,
		"control: with nothing sent the program waits on STATUS, 0xFE", "status %02X, %s" % (status, read.hex()))

	dump, run = start("alone", frames=3)
	run.communicate(timeout=ANSWER_SECONDS)
	read, status = vram(dump) if run.returncode == 0 else (b"", 0)
	check(read == bytes(COUNT) and status == 0xFE, "control: without --comms-link the program waits on STATUS",
		"status %02X, %s" % (status, read.hex()))

	dump, run = start("noar", "--comms-link", "0", frames=3, cart="ram-4m")
	_, log = run.communicate(timeout=ANSWER_SECONDS)
	check(run.returncode == 2 and "--comms-link" in log, "a slot with no Comms Link is refused", log[-300:])

	if failures:
		print("%d failed" % len(failures))
		return 1
	print("all passed")
	return 0


if __name__ == "__main__":
	sys.exit(main())
