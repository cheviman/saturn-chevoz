#!/usr/bin/env python3
"""
Name:         sci_echo.py
Description:  The SCI receives what --sci-in puts on the line (#348): sci/program.c echoes a file's bytes on the master
              and on the slave, polling and from RXI, and --sci-out gives them back, each a character's time after it
              came. A byte not read in time sets ORER, a wrong rate FER, a wrong parity PER, each with its control; with
              nothing put on the line nothing comes, and a run repeats exactly.
Version:      0.1.0
Created:      26-12-2026
Modified:     26-12-2026
Author:       Sebastian Toyos

Usage: sci_echo.py <chevoz_headless> <sh2eb-elf-gcc> <sh2eb-elf-objcopy> <work folder>
"""

import sys
from pathlib import Path

import sci_common as sci

FRAMES = 12
FRAME_OF_INPUT = 2       # about cycle 1,000,000: the program's receiver is on long before
FIRST = 1000000


def lines(cpu, items, gap=3 * sci.CHARACTER):
	"""--sci-in's lines for a CPU: items are bytes or (byte, options), each ending `gap` cycles after the last."""
	out, cycle = [], FIRST
	for item in items:
		byte, options = item if isinstance(item, tuple) else (item, "")
		out.append("%d %s %d %02x %s" % (FRAME_OF_INPUT, cpu, cycle, byte, options))
		cycle += gap
	return out


def main():
	headless, gcc, objcopy, work = sys.argv[1], sys.argv[2], sys.argv[3], Path(sys.argv[4])
	disc = sci.empty_disc(work)
	roms = {name: sci.build(gcc, objcopy, work, name, *defines) for name, defines in
		(("poll", []), ("rxi", ["RXI"]), ("poll-parity", ["PARITY"]), ("rxi-parity", ["RXI", "PARITY"]))}

	def echo(rom, name, text):
		(work / (name + ".in")).write_text("\n".join(text) + "\n", encoding="ascii")
		out = work / (name + ".out")
		sci.run(headless, disc, roms[rom], FRAMES, "--sci-in", work / (name + ".in"), "--sci-out", out)
		return sci.sci_out(out)

	master, slave = b"master, as sent\n", b"and the slave\x00\xff"
	for rom in ("poll", "rxi"):
		got = echo(rom, rom + "-echo", lines("master", list(master)) + lines("slave", list(slave)))
		sci.check(sci.text_of(got["master"]) == master, rom + "_master_echoes", sci.text_of(got["master"]))
		sci.check(sci.text_of(got["slave"]) == slave, rom + "_slave_echoes", sci.text_of(got["slave"]))
		# The echo's stop bit ends one character after the program had the byte, which was half a bit before its stop bit
		# ended: 10 bits less half of one, and the program's own cycles.
		late = [out - (FIRST + i * 3 * sci.CHARACTER) - (sci.CHARACTER - sci.BIT // 2)
			for i, (_, out, _) in enumerate(got["master"])]
		sci.check(late and all(0 <= c < 600 for c in late), rom + "_at_the_line's_time", late)
		again = echo(rom, rom + "-again", lines("master", list(master)) + lines("slave", list(slave)))
		sci.check(again == got, rom + "_repeats_exactly")

		# '#' stops the reading: the two bytes behind it, back to back, end while the first still waits.
		for first, expected, name in ((b"#", b"#!Oa", "unread_byte_sets_orer"), (b".", b".ab", "control_read_in_time")):
			got = echo(rom, rom + "-orer", lines("master", [first[0], ord("a"), ord("b")], sci.CHARACTER))
			sci.check(sci.text_of(got["master"]) == expected, rom + "_" + name, sci.text_of(got["master"]))
		# A sender at half the rate: H'F0's data bit 3, a 0, falls where the stop bit is read, and the line only rises
		# after it. The next byte is received once FER is cleared.
		for options, expected, name in (("bit=%d" % (2 * sci.BIT), b"!Fz", "wrong_rate_sets_fer"), ("", b"\xf0z", "control_right_rate")):
			got = echo(rom, rom + "-fer", lines("master", [(0xF0, options), ord("z")]))
			sci.check(sci.text_of(got["master"]) == expected, rom + "_" + name, sci.text_of(got["master"]))
		got = echo(rom, rom + "-stop", lines("master", [(ord("y"), "stop=0"), ord("z")]))
		sci.check(sci.text_of(got["master"]) == b"!Fz", rom + "_bad_stop_sets_fer", sci.text_of(got["master"]))
		for options, expected, name in (("format=8O1", b"!Pq", "wrong_parity_sets_per"), ("format=8E1", b"pq", "control_right_parity")):
			got = echo(rom + "-parity", rom + "-per", lines("master", [(ord("p"), options), ord("q")]))
			sci.check(sci.text_of(got["master"]) == expected, rom + "_" + name, sci.text_of(got["master"]))

	got = echo("poll", "nothing", [])
	sci.check(not got["master"] and not got["slave"], "control_an_empty_line_brings_nothing", got)
	return 1 if sci.failures else 0


if __name__ == "__main__":
	sys.exit(main())
