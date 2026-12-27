"""
 *    Name:         cd_drive.py
 *    Description:  The CD block's drive as the debugging core reads it (#320), through chevoz_headless --mcp's cd_drive,
 *                  on the high-level CD block, or with --firmware
 *                  on the SH-1 board running that image (#320's other half): there the FAD is the pickup's, within AHEAD sectors of the
 *                  report's while it plays. A boot ROM asks for the status until the drive pauses, sends a Play of a FAD range and
 *                  then reads CR4 for ever, so the block's periodic reports keep coming. Against those reports, read
 *                  from CR1-CR4 at the same point (the status code and the FAD in CR1 and CR3-CR4): cd_drive's status and
 *                  FAD are the report's, its range the one the Play asked for. A run that reads the drive at every frame
 *                  ends in the plain run's state, byte for byte. The board's reads are tests/cd/host_board.cpp's.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 """

import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mcp

check = mcp.check

CR1, CR2, CR3, CR4 = 0x25890018, 0x2589001C, 0x25890020, 0x25890024     # the CD block's registers (the A-bus's CS2)
PERIODIC = 0x20                      # CR1's bit 13: a periodic report
PAUSE, PLAY = 1, 3                   # status codes, CR1's bits 11-8
FIRST_FAD, COUNT = 0xA6, 0x400       # the Play's start and its count of sectors
FRAMES = 420
AHEAD = 2
BOARD_FRAMES = 480                   # the board's block takes its startup first
STATUS = ["busy", "pause", "standby", "play", "seek", "scan", "open", "nodisc", "retry", "error", "fatal"]


def MOVW_LOAD(m, n):
	return 0x6001 | n << 8 | m << 4      # MOV.W @Rm,Rn


def boot_rom():
	# The block keeps its "CDBLOCK" in CR1-CR4 until a command: Get Status (00H) until the answer says pause.
	items = [("lit", 1, CR1), ("lit", 4, CR4), ("label", "wait")]
	for register in (CR1, CR2, CR3, CR4):
		items += [("lit", 2, register), ("lit", 0, 0), mcp.MOVL(0, 2) - 1]     # MOV.W R0,@R2
	items += [("lit", 3, 0x20000), ("label", "delay"), 0x4310, ("bf", "delay"),                        # DT R3
		MOVW_LOAD(4, 0), MOVW_LOAD(1, 0), 0x4019, 0xC90F, 0x8800 | PAUSE, ("bf", "wait")]   # SHLR8; AND #0FH; CMP/EQ #1
	for register, value in ((CR1, 0x1080), (CR2, FIRST_FAD), (CR3, 0x0080), (CR4, COUNT)):
		items += [("lit", 2, register), ("lit", 0, value), mcp.MOVL(0, 2) - 1]    # MOV.W R0,@R2
	items += [("label", "poll"), MOVW_LOAD(4, 0), 0xAFFD, 0x0009]                 # BRA poll; NOP
	rom = bytearray(mcp.ROM_BYTES)
	rom[0:8] = mcp.CODE_AT.to_bytes(4, "big") + mcp.RESET_SP.to_bytes(4, "big")
	code = mcp.assemble(mcp.CODE_AT, items)
	rom[mcp.CODE_AT:mcp.CODE_AT + len(code)] = code
	return bytes(rom)


def registers(client):
	return [int(client.data("read_memory", {"address": "%08X" % at, "length": 2})["hex"], 16) for at in (CR1, CR2, CR3, CR4)]


def run(options):
	work = os.path.abspath(options.work)
	os.makedirs(work, exist_ok=True)
	bios = os.path.join(work, "cd-rom.bin")
	with open(bios, "wb") as f:
		f.write(boot_rom())
	frames = BOARD_FRAMES if options.firmware else FRAMES
	model = "board" if options.firmware else "high-level"
	disc = os.path.join(work, "cd-disc")
	mcp.disc_folder(disc)
	with open(os.path.join(disc, "ABS.TXT"), "wb") as f:    # sectors for the Play to run over
		f.write(bytes(0x200000))
	load = {"bios": bios, "disc": disc}
	if options.firmware:
		load["cdblock_firmware"] = os.path.abspath(options.firmware)
		reference = None
	else:
		reference = mcp.plain_state(options.headless, work, bios, disc, FRAMES, "cd-plain")

	# The firmware is the build's, outside the work folder: the server's files are in the folder that holds both (#357).
	files = os.path.commonpath([work] + ([os.path.abspath(options.firmware)] if options.firmware else []))
	client = mcp.Client(options.headless, os.path.join(work, "mcp-cd.log"), ["--files", files])
	try:
		listed = {t["name"] for t in client.request("tools/list")["result"]["tools"]}
		check("cd_drive" in listed, "tools/list has cd_drive")
		if reference is None:
			# The plain run of the board: the same load, run in one go.
			client.data("load", load)
			client.data("run", {"frames": frames})
			reference = mcp.saved(client, os.path.join(work, "cd-plain.state"))
		client.data("load", load)
		drives, compared, apart, ahead = [], [], [], set()
		for frame in range(1, frames + 1):
			client.data("run", {"frames": 1})
			d = client.data("cd_drive")
			drives.append(d)
			cr = registers(client)
			status = cr[0] >> 8
			if status & PERIODIC:
				fad = (cr[2] & 0xFF) << 16 | cr[3]
				compared.append((frame, status & 0x0F, fad))
				if options.firmware:
					# The board's FAD is the pickup's, the report's the firmware's, up to a report old: while playing the
					# pickup is there or a few sectors on; on a seek the report gives the target and isn't compared.
					differs = status & 0x0F == PLAY and not 0 <= d["fad"] - fad <= AHEAD
					if status & 0x0F == PLAY:
						ahead.add(d["fad"] - fad)
				else:
					differs = fad != d["fad"]
				if status & 0x0F != d["status_code"] or differs:
					apart.append((frame, "%04X %04X %04X %04X" % tuple(cr), d["status_code"], d["fad"]))
		check(mcp.saved(client, os.path.join(work, "cd-read.state")) == reference,
			"read at every frame, the run ends in the plain run's state, byte for byte")
	finally:
		client.close()

	if ahead:
		print("the pickup ahead of the report while playing, in sectors: %s" % sorted(ahead))
	playing = [c for c in compared if c[1] == PLAY]
	check(len(compared) > 100 and len(playing) > 30 and not apart,
		"%d periodic reports (%d playing): cd_drive's status and FAD are each one's" % (len(compared), len(playing)),
		"%d reports, apart %s" % (len(compared), apart[:5]))
	check(len({c[2] for c in playing}) > 30, "the FAD advances while it plays", str(playing[:3]))
	last = drives[-1]
	check(last["present"] and last["model"] == model and not last["audio"] and
		last["status"] == STATUS[last["status_code"]] and last["play_start"] == {"fad": FIRST_FAD} and
		last["play_end"] == {"fad": FIRST_FAD + COUNT}, "the range is the Play's, on a data track", json.dumps(last))
	check(drives[0]["play_start"] == {} and drives[0]["play_end"] == {}, "no range before the Play", json.dumps(drives[0]))


def main():
	parser = argparse.ArgumentParser()
	parser.add_argument("headless")
	parser.add_argument("work")
	parser.add_argument("--firmware")
	options = parser.parse_args()
	try:
		run(options)
	except mcp.Failure as failure:
		print("FAIL " + str(failure))
		return 1
	print("PASS")
	return 0


if __name__ == "__main__":
	sys.exit(main())
