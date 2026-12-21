"""
 *    Name:         write_back.py
 *    Description:  #265's measure: run_back_to_write walks the history back to the last SH-2 write of a range,
 *                  landing where a forward watchpoint stop would hold the machine. The slave's counter is walked
 *                  back one write at a time and matched against the forward run; a range nothing wrote leaves the
 *                  machine untouched, both between frames and inside one held by a breakpoint; the master's one-time
 *                  setup write is found across frames.
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
"""

import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mcp
import rewind

COUNT = 0x06080000                   # the slave's counter, cache-through of mcp.SLAVE_COUNT
FLAG = 0x20280000                    # the master's one-time setup write
NEVER_WRITTEN = 0x06040000           # nothing in the synthetic program ever stores here


def run(options):
	headless = options.headless
	work = os.path.abspath(options.work)
	os.makedirs(work, exist_ok=True)
	bios = os.path.join(work, "count-rom.bin")
	with open(bios, "wb") as f:
		f.write(mcp.boot_rom())
	disc = os.path.join(work, "empty.cd")
	mcp.disc_folder(disc)

	a = rewind.start(headless, work, "a")
	a.data("load", {"bios": bios, "disc": disc})
	a.data("history", {"interval": 10, "keep": 100})
	b = rewind.start(headless, work, "b")
	b.data("load", {"bios": bios, "disc": disc})
	b.data("history", {"interval": 10, "keep": 100})
	rewind.run_frames(a, 30)
	rewind.run_frames(b, 30)

	# 1. Mid-frame, walking back: the run back stands where the forward watchpoint run stopped.
	# The server numbers its points itself, so the ids it answers are the ones that remove them.
	watch = {}
	for c in (a, b):
		watch[c] = c.data("add_watchpoint", {"address": "%08X" % COUNT, "length": 4, "cpu": "slave"})["id"]
	stops = [a.data("run", {"frames": 1})["stop"] for _ in range(3)]
	for i, s in enumerate(stops):
		mcp.check(s["kind"] == "watchpoint" and s["processor"] == "slave" and s["in_frame"],
			"the forward run's stop %d is a slave watchpoint inside the frame" % (i + 1), str(s)[:200])
	mcp.check(int(stops[1]["value"], 16) == int(stops[0]["value"], 16) + 1 and
		int(stops[2]["value"], 16) == int(stops[1]["value"], 16) + 1,
		"the slave's counter goes up by 1 at each watchpoint stop",
		"%s %s %s" % (stops[0]["value"], stops[1]["value"], stops[2]["value"]))
	for _ in range(2):
		b.data("run", {"frames": 1})
	for c in (a, b):
		c.data("remove_point", {"id": watch[c]})
	back = a.data("run_back_to_write", {"address": "%08X" % COUNT, "length": 4})["stop"]
	mcp.check(back["kind"] == "watchpoint" and back["id"] == 0 and back["processor"] == "slave" and back["in_frame"],
		"the run back stops on a slave watchpoint inside the frame", str(back)[:200])
	mcp.check(int(back["pc"], 16) == int(stops[1]["pc"], 16),
		"the run back stops where the second forward stop stood", "%s / %s" % (back["pc"], stops[1]["pc"]))
	mcp.check(int(back["value"], 16) == int(stops[1]["value"], 16),
		"the run back reports the second forward stop's value", "%s / %s" % (back["value"], stops[1]["value"]))
	mcp.check(rewind.point(a, True) == rewind.point(b, True),
		"the run back stands where the forward watchpoint run stopped")
	hashes = [a.data("run", {"frames": 1, "hashes": True})["hashes"][-1],
		b.data("run", {"frames": 1, "hashes": True})["hashes"][-1]]
	mcp.check(hashes[0]["state"] == hashes[1]["state"] and hashes[0]["picture"] == hashes[1]["picture"],
		"the frame's end from both points is one machine", "%s / %s" % (hashes[0], hashes[1]))

	# 2. Control, between frames: a range nothing wrote leaves the machine untouched.
	before = a.data("status")
	before_point = rewind.point(a, True)
	result = a.tool("run_back_to_write", {"address": "%08X" % NEVER_WRITTEN, "length": 4}, fails=True)
	mcp.check("no SH-2 wrote" in result["content"][0]["text"],
		"a range nothing wrote fails with 'no SH-2 wrote'", result["content"][0]["text"][:200])
	after = a.data("status")
	mcp.check(after["frame"] == before["frame"] and after["in_frame"] == before["in_frame"] and
		after["stop"] == before["stop"],
		"a failed run back leaves the status as it was", "%s / %s" % (before["stop"], after["stop"]))
	mcp.check(rewind.point(a, True) == before_point,
		"a failed run back leaves every register and the memories as they were")
	hashes = [a.data("run", {"frames": 1, "hashes": True})["hashes"][-1],
		b.data("run", {"frames": 1, "hashes": True})["hashes"][-1]]
	mcp.check(hashes[0]["state"] == hashes[1]["state"],
		"the machine that was left untouched goes on as the other one")

	# 3. Control, inside a frame held by a breakpoint: the same failure, the same untouched machine.
	breaks = {}
	for c in (a, b):
		breaks[c] = c.data("add_breakpoint", {"cpu": "master", "address": "%08X" % mcp.MASTER_LOOP})["id"]
		c.data("run", {"frames": 1})
		c.data("remove_point", {"id": breaks[c]})
	before = a.data("status")
	before_point = rewind.point(a, True)
	result = a.tool("run_back_to_write", {"address": "%08X" % NEVER_WRITTEN, "length": 4}, fails=True)
	mcp.check("no SH-2 wrote" in result["content"][0]["text"],
		"inside a frame, a range nothing wrote fails with 'no SH-2 wrote'", result["content"][0]["text"][:200])
	after = a.data("status")
	mcp.check(after["frame"] == before["frame"] and after["in_frame"] == before["in_frame"] and
		after["stop"] == before["stop"],
		"inside a frame, a failed run back leaves the status as it was", "%s / %s" % (before["stop"], after["stop"]))
	mcp.check(rewind.point(a, True) == before_point == rewind.point(b, True),
		"inside a frame, a failed run back leaves the machine where it stood")
	hashes = [a.data("run", {"frames": 1, "hashes": True})["hashes"][-1],
		b.data("run", {"frames": 1, "hashes": True})["hashes"][-1]]
	mcp.check(hashes[0]["state"] == hashes[1]["state"],
		"held inside the frame, the machine left untouched goes on as the other one")

	# 4. Between frames, across frames: every write back is the one before it.
	v = int.from_bytes(a.read_memory(COUNT, 4), "big")
	back = a.data("run_back_to_write", {"address": "%08X" % COUNT, "length": 4})["stop"]
	mcp.check(back["processor"] == "slave" and int(back["value"], 16) == v,
		"the last write of the counter is the one the memory holds", "%s / %08X" % (back["value"], v))
	back = a.data("run_back_to_write", {"address": "%08X" % COUNT, "length": 4})["stop"]
	mcp.check(back["processor"] == "slave" and int(back["value"], 16) == v - 1,
		"called again, the run back goes to the write before that one", "%s / %08X" % (back["value"], v - 1))

	# 5. Long ago: the master's one-time setup write, found across frames and matched against a fresh machine.
	back = a.data("run_back_to_write", {"address": "%08X" % FLAG, "length": 4})["stop"]
	mcp.check(back["processor"] == "master" and int(back["value"], 16) == 1,
		"the master's setup write is found across frames, with its value 1", str(back)[:200])
	c = rewind.start(headless, work, "c")
	c.data("load", {"bios": bios, "disc": disc})
	c.data("history", {"interval": 10, "keep": 100})
	watch = c.data("add_watchpoint", {"address": "%08X" % FLAG, "length": 4, "cpu": "both"})["id"]
	stop = c.data("run", {"frames": 40})["stop"]
	mcp.check(stop["kind"] == "watchpoint" and stop["processor"] == "master",
		"a fresh machine's forward run stops on the master's write of the flag", str(stop)[:200])
	mcp.check(int(stop["pc"], 16) == int(back["pc"], 16) and int(stop["value"], 16) == 1,
		"the forward stop stands where the run back left the machine, with the value 1",
		"%s / %s" % (stop["pc"], back["pc"]))
	mcp.check(rewind.point(c, True) == rewind.point(a, True),
		"a fresh machine's watchpoint stop stands where the run back left the machine")
	c.data("remove_point", {"id": watch})
	hashes = [a.data("run", {"frames": 1, "hashes": True})["hashes"][-1],
		c.data("run", {"frames": 1, "hashes": True})["hashes"][-1]]
	mcp.check(hashes[0]["state"] == hashes[1]["state"],
		"the frame's end from the watchpoint stop and from the run back is one machine", "%s / %s" % (hashes[0], hashes[1]))

	# 6. Every client ends.
	c.close()
	b.close()
	code = a.close()
	mcp.check(code == 0, "the server ends when stdin does", "exit %d" % code)


def main():
	parser = argparse.ArgumentParser(description="#265's measure: run_back_to_write walks the history back to the last write.")
	parser.add_argument("headless")
	parser.add_argument("work")
	options = parser.parse_args()
	try:
		run(options)
	except mcp.Failure as f:
		print("FAIL " + str(f))
		return 1
	print("PASS")
	return 0


if __name__ == "__main__":
	sys.exit(main())
