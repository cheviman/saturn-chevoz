#!/usr/bin/env python3
# Name:         fullset_copies.py
# Description:  The files chevoz takes from saturn-fullset, kept byte for byte in third_party/saturn-fullset (#300):
#               checks them against a saturn-fullset tree, or copies them from one. saturn-fullset is their source;
#               chevoz carries them so a clone of it builds and tests with no saturn-fullset beside it.
# Version:      0.1.0
# Created:      21-12-2026
# Modified:     21-12-2026
# Author:       Sebastian Toyos
#
#     py tools/fullset_copies.py check <saturn-fullset tree>
#     py tools/fullset_copies.py update <saturn-fullset tree>
#
# check: exit 0 when every copy is its file in the tree, 1 when one differs or is missing (each one named), 2 when the
# tree isn't a saturn-fullset one. update: copies every file and writes the tree's commit to SOURCE.txt.
# CMakeLists.txt runs check as the ctest fullset_copies when chevoz is saturn-fullset's emu/ (#300), so a change to
# one side fails that tree's tests until the other side has it.

import pathlib
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
COPIES = ROOT / "third_party" / "saturn-fullset"

# Each file, by its path in saturn-fullset, which is its path under COPIES too.
FILES = [
	"LICENSE",                                      # MIT: what lets GPL v2 or later code carry the rest
	"tools/disc/satdisc.c",                         # the satdisc the disc folder test builds (#15)
	"tools/disc/satdisc_iso.c",                     # the disc folder's image, built in memory (#15)
	"tools/disc/satdisc_iso.h",
	"tools/dsp/dsp_dis.c",                          # the SCU DSP disassembler of the headless's dumps
	"tools/dsp/dsp_dis.h",
	"tools/dsp/dsp_isa.h",
	"tools/sym/elf.c",                              # the MCP's symbols: an ELF's sections and symbols (#291)
	"tools/sym/elf.h",
	"tools/sym/dwarf_line.c",                       # and its .debug_line's rows, for file:line (#291)
	"tools/sym/dwarf_line.h",
	"tools/sym/cursor.h",
	"tools/sym/dwarf_info.c",                       # and .debug_info's inlined calls, to name who wrote (#321)
	"tools/sym/dwarf_info.h",
	"tools/cmake/sources_stamp.cmake",              # chevoz_headless.sources (cheviman/saturn-fullset#748)
	"tools/third_party/stb/stb_image.h",            # the window's gallery pictures
	"sdk/tests/vdp1_timing/vdp1_timing_test.h",     # tests/vdp1/draw_time.cpp
	"sdk/tests/vdp1_timing/vdp1_timing_parts.h",
	"sdk/samples/asset/make_expected.py",           # tests/compare/frame_png.py's PNG reader
	"sdk/janus/libjanus/kernel/mm/mm_layout.h",     # debug/heaps.cpp: the heaps' layout (#263)
]


def is_fullset(tree):
	return (tree / "sdk" / "CMakeLists.txt").is_file() and (tree / "tools" / "cmake" / "sources_stamp.cmake").is_file()


def check(tree):
	differ = []
	for rel in FILES:
		mine, theirs = COPIES / rel, tree / rel
		if not mine.is_file():
			differ.append("%s: no copy in %s" % (rel, COPIES))
		elif not theirs.is_file():
			differ.append("%s: not in %s" % (rel, tree))
		elif mine.read_bytes() != theirs.read_bytes():
			differ.append("%s: the copy differs from %s's" % (rel, tree))
	for line in differ:
		print("DIFFERS " + line)
	if differ:
		print("%d of %d copies differ: py tools/fullset_copies.py update <tree> takes saturn-fullset's" % (len(differ), len(FILES)))
		return 1
	print("all %d copies are saturn-fullset's files" % len(FILES))
	return 0


def update(tree):
	for rel in FILES:
		dst = COPIES / rel
		dst.parent.mkdir(parents=True, exist_ok=True)
		shutil.copyfile(tree / rel, dst)
	git = subprocess.run(["git", "-C", str(tree), "log", "-1", "--format=%H %cs"], capture_output=True, text=True)
	dirty = subprocess.run(["git", "-C", str(tree), "status", "--porcelain", "--"] + FILES, capture_output=True, text=True)
	source = git.stdout.strip() if git.returncode == 0 else "unknown"
	if dirty.stdout.strip():
		source += " with uncommitted changes to these files"
	(COPIES / "SOURCE.txt").write_text(
		"Copied from cheviman/saturn-fullset at %s by tools/fullset_copies.py (#300).\n"
		"Byte for byte: change them in saturn-fullset, then update.\n" % source, encoding="utf-8", newline="\n")
	print("copied %d files from %s (%s)" % (len(FILES), tree, source))
	return 0


def main(argv):
	if len(argv) != 3 or argv[1] not in ("check", "update"):
		sys.stderr.write("usage: py tools/fullset_copies.py check|update <saturn-fullset tree>\n")
		return 2
	tree = pathlib.Path(argv[2]).resolve()
	if not is_fullset(tree):
		sys.stderr.write("%s is not a saturn-fullset tree (no sdk/CMakeLists.txt or tools/cmake/sources_stamp.cmake)\n" % tree)
		return 2
	return check(tree) if argv[1] == "check" else update(tree)


if __name__ == "__main__":
	sys.exit(main(sys.argv))
