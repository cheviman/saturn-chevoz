"""
 *    Name:         who.py
 *    Description:  vram_map's writers by the source's functions (#321), on tests/debug/who.c built here: a copy
 *                  routine is named with the loader that called it, and a write with the function the compiler inlined
 *                  it from. Control: the run's state hashes with the writes recorded are those without.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
"""

import os
import subprocess
import sys

import mcp


def main():
	headless, gcc, objcopy, work = sys.argv[1], sys.argv[2], sys.argv[3], os.path.abspath(sys.argv[4])
	here = os.path.dirname(os.path.abspath(__file__))
	os.makedirs(work, exist_ok=True)
	elf, rom = os.path.join(work, "who.elf"), os.path.join(work, "who.bin")
	subprocess.run([gcc, "-m2", "-mb", "-O2", "-g", "-ffreestanding", "-nostdlib", "-T", os.path.join(here, "gdb", "target.ld"),
		os.path.join(here, "who.c"), "-o", elf], check=True)
	subprocess.run([objcopy, "-O", "binary", elf, rom], check=True)
	with open(rom, "rb") as f:
		image = f.read()
	with open(rom, "wb") as f:
		f.write(image + bytes(mcp.ROM_BYTES - len(image)))

	hashes = {}
	for record in (True, False):
		client = mcp.Client(headless, os.path.join(work, "mcp-%d.log" % record))
		client.request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "who", "version": "1"}})
		client.data("load", {"bios": rom, "record_writes": record})
		hashes[record] = [(h["picture"], h["state"]) for h in client.data("run", {"frames": 3, "hashes": True})["hashes"]]
		if record:
			def writers(memory):
				regions = client.data("vram_map", {"memory": memory, "elf": elf})["regions"]
				return sorted({w for r in regions for w in r["writers"]})
			sound = writers("sound-ram")
			mcp.check(len(sound) == 2 and any(w.startswith("master _copy") and w.endswith(" from _load_driver in _start") for w in sound),
				"the copy routine's writes are named with the loader that asked", str(sound))
			mcp.check("master _load_word in _start" in sound, "a write of an inlined function is named by it", str(sound))
		client.process.stdin.close()
		client.process.wait(timeout=60)
	mcp.check(len(hashes[True]) == 3 and hashes[True] == hashes[False], "the frames' hashes are the same with the writes recorded")
	print("who: all checks passed")
	return 0


if __name__ == "__main__":
	try:
		sys.exit(main())
	except mcp.Failure as e:
		print("FAIL " + str(e))
		sys.exit(1)
