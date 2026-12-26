"""
 *    Name:         sh2_disasm.py
 *    Description:  Every 16-bit word, as the SH-2 disassembler writes it (#92), against GNU binutils for sh2eb: as
 *                  assembles each instruction back to the same word, and the words the disassembler calls data are the
 *                  ones objdump does. Control: a row with its operands swapped doesn't assemble back.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
"""

import os
import re
import struct
import subprocess
import sys

WORDS = 0x10000


def listing(tool, work, name, options):
	path = os.path.join(work, name + ".txt")
	subprocess.run([tool, path] + options, check=True)
	with open(path) as f:
		return [line.rstrip("\n").split("\t") for line in f]


def assembled(as_, objcopy, work, name, rows):
	"""The words as assembles the rows to, one each; an instruction that names an address gets it as . + distance."""
	source = os.path.join(work, name + ".s")
	with open(source, "w") as f:
		for data, distance, text in rows:
			if int(distance) or "0x" in text and data == "0":
				text = re.sub(r"0x[0-9A-F]{8}", ". + (%s)" % distance, text)
			f.write("\t%s\n" % text)
	obj, raw = os.path.join(work, name + ".o"), os.path.join(work, name + ".bin")
	subprocess.run([as_, "--isa=sh2", "-big", "-o", obj, source], check=True, capture_output=True)
	subprocess.run([objcopy, "-O", "binary", "-j", ".text", obj, raw], check=True)
	with open(raw, "rb") as f:
		bytes_ = f.read()
	return [struct.unpack_from(">H", bytes_, i)[0] for i in range(0, len(bytes_) - 1, 2)]


def main():
	tool, as_, objcopy, objdump, work = sys.argv[1:6]
	os.makedirs(work, exist_ok=True)
	rows = listing(tool, work, "all", [])
	assert len(rows) == WORDS
	words = assembled(as_, objcopy, work, "all", rows)
	wrong = [i for i in range(WORDS) if i >= len(words) or words[i] != i]
	if wrong or len(words) < WORDS:
		print("FAIL %d words don't assemble back, the first %04X: %s" % (len(wrong), wrong[0], rows[wrong[0]][2]))
		return 1

	raw = os.path.join(work, "every-word.bin")
	with open(raw, "wb") as f:
		f.write(b"".join(struct.pack(">H", i) for i in range(WORDS)))
	out = subprocess.run([objdump, "-D", "-z", "-b", "binary", "-m", "sh2", "-EB", raw], check=True, capture_output=True, text=True).stdout
	theirs = {int(m.group(1), 16) // 2 for m in re.finditer(r"^\s*([0-9a-f]+):\t[0-9a-f]{2} [0-9a-f]{2} *\t\.word", out, re.M)}
	ours = {i for i in range(WORDS) if rows[i][0] == "1"}
	if ours != theirs:
		apart = sorted(ours ^ theirs)
		print("FAIL %d words are data for one and not the other (ours %d, objdump's %d), the first %04X: %s"
			% (len(apart), len(ours), len(theirs), apart[0], rows[apart[0]][2]))
		return 1

	swapped = assembled(as_, objcopy, work, "swapped", listing(tool, work, "swapped", ["--swap"]))
	if swapped == words:
		print("FAIL control: MOV Rn,Rm for MOV Rm,Rn assembles back too")
		return 1
	print("sh2_disasm: %d words assemble back, %d of them data for both" % (WORDS, len(ours)))
	return 0


if __name__ == "__main__":
	sys.exit(main())
