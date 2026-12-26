"""
 *    Name:         sound_slots.py
 *    Description:  The SCSP's slots as the chip runs them (#319), through chevoz_headless --mcp's sound_slots. A boot ROM
 *                  keys slot 0 on (a forward loop of 4000H samples, OCT 0 FNS 0: one sample of it a sample of output;
 *                  AR 1FH, D1R 0CH, KRS off) and, some 30 frames later, keys it off (RR 0EH). Against the console's
 *                  envelope rates (tests/scsp/envelope.cpp, cheviman/saturn-fullset#202: with KRS off an even rate R
 *                  steps the level once every 2^(13 - R/2) samples): the level's rise is the position's advance over
 *                  128 samples in decay 1 and over 64 in the release. The position, segment and level are also the ones
 *                  $408 gives for the slot (ST-077-R2: CA, SGC, EG). A run that reads the slots at every frame ends in
 *                  the plain run's state, byte for byte.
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

SCSP = 0x25B00000                    # the SCSP's registers (SCU User's Manual, Figure 1.3, p. 4), slot 0's first
LOOP_SAMPLES = 0x4000
START = 0x10000                      # SA, in sound RAM
AR, D1R, DL, RR, KRS_OFF = 0x1F, 0x0C, 0x1F, 0x0E, 0x0F
LPCTL_FORWARD, KYONB, KYONEX = 1 << 5, 1 << 11, 1 << 12
# Slot 0's words (ST-077-R2 p. 25, Figure 4.2), $00 last: KYONEX starts the slot.
KEY_ON = [(0x02, START & 0xFFFF), (0x04, 0), (0x06, LOOP_SAMPLES), (0x08, D1R << 6 | AR), (0x0A, KRS_OFF << 10 | DL << 5 | RR),
	(0x0C, 0), (0x0E, 0), (0x10, 0), (0x12, 0), (0x14, 0), (0x16, 0xE000),
	(0x00, KYONEX | KYONB | LPCTL_FORWARD | START >> 16)]
KEY_OFF = KYONEX | LPCTL_FORWARD | START >> 16
DECAY_SAMPLES = 1 << (13 - D1R // 2)     # samples a level step
RELEASE_SAMPLES = 1 << (13 - RR // 2)
DELAY_PASSES = 0x480000                  # DT/BF passes before the key off: about 30 frames of the SH-2
FRAMES = 60
SAMPLES_A_FRAME = 44100 / (60 / 1.001)   # NTSC


def MOVW(m, n):
	return 0x2001 | n << 8 | m << 4      # MOV.W Rm,@Rn


def boot_rom():
	items = []
	for offset, value in KEY_ON:
		items += [("lit", 1, SCSP + offset), ("lit", 0, value), MOVW(0, 1)]
	items += [("lit", 2, DELAY_PASSES), ("label", "delay"), 0x4210, ("bf", "delay"),   # DT R2; BF delay
		("lit", 1, SCSP), ("lit", 0, KEY_OFF), MOVW(0, 1),
		("label", "end"), 0xAFFE, 0x0009]                                             # BRA end; NOP
	rom = bytearray(mcp.ROM_BYTES)
	rom[0:8] = mcp.CODE_AT.to_bytes(4, "big") + mcp.RESET_SP.to_bytes(4, "big")
	code = mcp.assemble(mcp.CODE_AT, items)
	rom[mcp.CODE_AT:mcp.CODE_AT + len(code)] = code
	return bytes(rom)


def slot0(client):
	slots = client.data("sound_slots")["slots"]
	check_silent = [s for s in slots[1:] if s["sounding"] or s["key_on"] or s["position"] or s["level"] != 0x3FF]
	if check_silent:
		raise mcp.Failure("a slot nobody keyed on sounds: %s" % json.dumps(check_silent[0]))
	return slots[0]


def call_408(client, s):
	"""The slot's CA, SGC and EG as $408 gives them (MSLC 0 since power on)."""
	w = int(client.data("read_memory", {"address": "%08X" % (SCSP + 0x408), "length": 2})["hex"], 16)
	want = (s["position"] >> 12 & 0xF) << 7 | ["attack", "decay1", "decay2", "release"].index(s["phase"]) << 5 | s["level"] >> 5
	check(w & 0x07FF == want, "$408 gives the same CA, segment and level: %04X" % w, "%04X for %s" % (w, json.dumps(s)))


def advance(a, b, frames):
	"""The samples between two positions, `frames` frames apart (less than a loop)."""
	d = (b["position"] - a["position"]) % LOOP_SAMPLES
	if not (frames - 1) * SAMPLES_A_FRAME <= d <= (frames + 1) * SAMPLES_A_FRAME:
		raise mcp.Failure("%d samples in %d frames" % (d, frames))
	return d


def run(options):
	work = os.path.abspath(options.work)
	os.makedirs(work, exist_ok=True)
	bios = os.path.join(work, "slot-rom.bin")
	with open(bios, "wb") as f:
		f.write(boot_rom())
	disc = os.path.join(work, "slot-disc")
	mcp.disc_folder(disc)
	reference = mcp.plain_state(options.headless, work, bios, disc, FRAMES, "slots-plain")

	client = mcp.Client(options.headless, os.path.join(work, "mcp-slots.log"))
	try:
		client.data("load", {"bios": bios, "disc": disc})
		s = slot0(client)
		check(not s["sounding"] and s["level"] == 0x3FF and s["position"] == 0 and s["phase"] == "release",
			"at power on slot 0 is off", json.dumps(s))
		read = {}
		for frame in range(1, FRAMES + 1):
			client.data("run", {"frames": 1})
			read[frame] = slot0(client)
			if frame in (5, 15, 55):
				call_408(client, read[frame])
		check(mcp.saved(client, os.path.join(work, "slots-read.state")) == reference,
			"read at every frame, the run ends in the plain run's state, byte for byte")
	finally:
		client.close()

	a, b = read[5], read[15]
	check(a["sounding"] and a["key_on"] and a["phase"] == "decay1" and a["format"] == "pcm16" and a["loop"] == "forward" and
		a["start"] == "%08X" % START and a["loop_start"] == 0 and a["loop_end"] == LOOP_SAMPLES and a["ar"] == AR and
		a["d1r"] == D1R and a["dl"] == DL and a["rr"] == RR and a["disdl"] == 7 and a["octave"] == 0 and a["fns"] == 0,
		"keyed on, slot 0 is in decay 1 with its registers", json.dumps(a))
	samples = advance(a, b, 10)
	check(b["phase"] == "decay1" and abs((b["level"] - a["level"]) - samples / DECAY_SAMPLES) <= 1,
		"in decay 1 the level rose %d in %d samples: one every %d, the console's D1R %02XH" %
		(b["level"] - a["level"], samples, DECAY_SAMPLES, D1R), "%d %d" % (a["level"], b["level"]))
	released = [f for f in read if read[f]["phase"] == "release"]
	check(released and released[0] > 15 and released[0] < 45, "the key off came", str(released[:1]))
	f = released[0] + 1
	a, b = read[f], read[f + 10]
	samples = advance(a, b, 10)
	check(not a["key_on"] and a["sounding"] and abs((b["level"] - a["level"]) - samples / RELEASE_SAMPLES) <= 2,
		"released, the level rose %d in %d samples: one every %d, the console's RR %02XH" %
		(b["level"] - a["level"], samples, RELEASE_SAMPLES, RR), "%s %s" % (json.dumps(a), json.dumps(b)))


def main():
	parser = argparse.ArgumentParser()
	parser.add_argument("headless")
	parser.add_argument("work")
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
