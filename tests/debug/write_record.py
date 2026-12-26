"""
 *    Name:         write_record.py
 *    Description:  Who wrote what vram_map lists (#321), through chevoz_headless --mcp with load's record_writes. A boot
 *                  ROM writes each memory with each kind of writer, at places and from instructions this file knows:
 *                  the master a VDP1 end code, the back screen's colour, a colour RAM word and a sound RAM word; the SCU's
 *                  DMA, level 0, the second half of the VDP1's table; the sound 68000 a sound RAM word of its own.
 *                  The maps must name each by it. With the record off no region has writers, sound-ram is refused, and
 *                  with it on or off the run ends in the plain run's state, byte for byte.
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

FRAMES = 60
SOUND, VDP1, VDP2, CRAM, VDP2_REGS, SCU = 0x25A00000, 0x25C00000, 0x25E00000, 0x25F00000, 0x25F80000, 0x25FE0000
SMPC_COMREG, SNDON = 0x2010001F, 0x06
SOURCE = 0x06010000                  # work RAM: what the DMA copies
# The 68000's program: MOVE.W #1234H,(2000H).L; BRA.S to itself. Its vectors: SSP 1000H, PC 400H.
M68K_PC, M68K_AT = 0x400, 0x2000


def boot_rom():
	"""The ROM, and the addresses of the master's store instructions by what they write."""
	items, stores = [], {}

	def store(name, address, value, byte=False):
		items.append(("lit", 2, address))
		items.append(("lit", 0, value))
		items.append(("mark", name))
		items.append(0x2200 if byte else mcp.MOVL(0, 2))      # MOV.B / MOV.L R0,@R2

	store("vectors-sp", SOUND + 0, 0x00001000)
	store("vectors-pc", SOUND + 4, M68K_PC)
	store("code", SOUND + M68K_PC, 0x33FC1234)
	store("code2", SOUND + M68K_PC + 4, M68K_AT)
	store("code3", SOUND + M68K_PC + 8, 0x60FE0000)
	store("sound", SOUND + 0x1000, 0xCAFE0001)
	store("vdp1", VDP1 + 0, 0x80000000)
	store("back", VDP2 + 0, 0x001F001F)
	store("cram", CRAM + 0x100, 0x7FFF7FFF)
	store("tvmd", VDP2_REGS + 0, 0x80000000)
	store("source", SOURCE, 0x11223344)
	# SCU DMA level 0: D0R, D0W, D0C, D0AD (read 4, write 2), D0MD (start factor 7), D0EN with the go bit.
	store("d0r", SCU + 0x00, SOURCE)
	store("d0w", SCU + 0x04, VDP1 + 0x10)
	store("d0c", SCU + 0x08, 4)
	store("d0ad", SCU + 0x0C, 0x101)
	store("d0md", SCU + 0x14, 7)
	store("d0en", SCU + 0x10, 0x101)
	store("sndon", SMPC_COMREG, SNDON, byte=True)
	items += [("label", "loop"), 0xAFFE, 0x0009]                                  # BRA to itself; NOP
	address, code = mcp.CODE_AT, []
	for item in items:
		if isinstance(item, tuple) and item[0] == "mark":
			stores[item[1]] = address
			continue
		code.append(item)
		if not (isinstance(item, tuple) and item[0] == "label"):
			address += 2
	rom = bytearray(mcp.ROM_BYTES)
	rom[0:8] = mcp.CODE_AT.to_bytes(4, "big") + mcp.RESET_SP.to_bytes(4, "big")
	assembled = mcp.assemble(mcp.CODE_AT, code)
	rom[mcp.CODE_AT:mcp.CODE_AT + len(assembled)] = assembled
	return bytes(rom), stores


def writers(regions, start):
	found = [r for r in regions if int(r["start"], 16) <= start < int(r["end"], 16)]
	return sorted({w for r in found for w in r["writers"]})


def run(options):
	work = os.path.abspath(options.work)
	os.makedirs(work, exist_ok=True)
	bios = os.path.join(work, "record-rom.bin")
	rom, stores = boot_rom()
	with open(bios, "wb") as f:
		f.write(rom)
	reference = mcp.plain_state(options.headless, work, bios, "", FRAMES, "record-plain")
	master = lambda name: "master %08X" % stores[name]

	for record in (True, False):
		client = mcp.Client(options.headless, os.path.join(work, "mcp-record-%d.log" % record))
		try:
			client.data("load", {"bios": bios, "record_writes": record})
			client.data("run", {"frames": FRAMES})
			vdp1 = client.data("vram_map", {"memory": "vdp1-vram"})["regions"]
			vdp2 = client.data("vram_map", {"memory": "vdp2-vram"})["regions"]
			if record:
				sound = client.data("vram_map", {"memory": "sound-ram"})["regions"]
				check(writers(vdp1, 0) == sorted([master("vdp1"), "scu-dma 0 %08X" % stores["d0en"]]),
					"the VDP1's table: the master's store and SCU DMA level 0's, by the instruction that enabled it", str(vdp1))
				check(writers(vdp2, 0) == [master("back")], "the back screen: the master's store", str(vdp2))
				check(writers(sound, 0x1000) == [master("sound")], "sound RAM: the master's word", str(sound[:8]))
				by = writers(sound, M68K_AT)
				check(len(by) == 1 and by[0].startswith("68000 ") and M68K_PC <= int(by[0].split()[1], 16) <= M68K_PC + 8,
					"sound RAM: the 68000's word, by its instruction", str(by))
				cram = client.data("read_memory", {"address": "%08X" % (CRAM + 0x100), "length": 2})
				check(cram["hex"].upper() == "7FFF", "the colour RAM write was made", str(cram))
			else:
				check(all(r["writers"] == [] for r in vdp1 + vdp2), "record off: no region has writers", str(vdp1))
				refused = False
				try:
					client.data("vram_map", {"memory": "sound-ram"})
				except mcp.Failure:
					refused = True
				check(refused, "record off: sound-ram is refused")
			check(mcp.saved(client, os.path.join(work, "record-%d.state" % record)) == reference,
				"record %s: the run ends in the plain run's state, byte for byte" % ("on" if record else "off"))
		finally:
			client.close()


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
