#!/usr/bin/env python3
# Name:         frame_png.py
# Description:  Compares two pictures of a frame pixel by pixel, RGBA, decoded: the native headless's
#               (chevoz_headless --png) against sdk/tests/frame.mjs's from htmlsaturn (#35). The files'
#               bytes differ (the native writes stored deflate blocks, the JS zlib's), the pixels must not.
# Version:      0.1.1
# Created:      22-11-2026
# Modified:     21-12-2026 (0.1.1: the reader from chevoz's copy of saturn-fullset's, #300)
# Author:       Sebastian Toyos
#
#     py emu/tests/compare/frame_png.py <native.png> <reference.png>
#
# Exit: 0 identical, 1 they differ (how many pixels, and the first one), 2 a file can't be read.

import importlib.util
import sys
from pathlib import Path

# The PNG reader is saturn-fullset's asset sample's (sdk/samples/asset/make_expected.py), not a second one: chevoz
# carries it byte for byte (#300).
READER = Path(__file__).resolve().parents[2] / "third_party" / "saturn-fullset" / "sdk" / "samples" / "asset" / "make_expected.py"


def load_reader():
	spec = importlib.util.spec_from_file_location("asset_make_expected", READER)
	mod = importlib.util.module_from_spec(spec)
	spec.loader.exec_module(mod)
	return mod.read_png


def main(argv):
	if len(argv) != 3:
		sys.stderr.write("usage: py emu/tests/compare/frame_png.py <native.png> <reference.png>\n")
		return 2
	read_png = load_reader()
	pics = []
	for path in argv[1:]:
		try:
			pics.append(read_png(path))
		except (OSError, ValueError) as e:
			sys.stderr.write("%s: %s\n" % (path, e))
			return 2
	(wa, ha, rows_a), (wb, hb, rows_b) = pics
	if (wa, ha) != (wb, hb):
		print("FAIL size: %dx%d against %dx%d" % (wa, ha, wb, hb))
		return 1
	differ, first = 0, None
	for y in range(ha):
		for x in range(wa):
			# Colour type 2 has no alpha: read as opaque, as a viewer would.
			pa, pb = tuple(rows_a[y][x]) + (255,) * (4 - len(rows_a[y][x])), tuple(rows_b[y][x]) + (255,) * (4 - len(rows_b[y][x]))
			if pa != pb:
				differ += 1
				if first is None:
					first = (x, y, pa, pb)
	if differ:
		x, y, pa, pb = first
		print("FAIL %d of %d pixels differ; first at (%d, %d): %s against %s" % (differ, wa * ha, x, y, pa, pb))
		return 1
	print("ok   %dx%d, all %d pixels identical" % (wa, ha, wa * ha))
	return 0


if __name__ == "__main__":
	sys.exit(main(sys.argv))
