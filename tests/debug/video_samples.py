"""
 *    Name:         video_samples.py
 *    Description:  The video viewers (#262) against what two SDK samples' sources say they draw, through the MCP tools
 *                  vdp1_list, vdp1_dots, vdp2_screens, vdp2_cycles and vram_map. Every expectation comes from a
 *                  source, never from a frame.
 *                  primitives: its drawScene's calls, drawn by the SDK's reference.py from main.c, and the commands
 *                  game2d.h says each takes (one polygon a rectangle, one line, a box a row width of a circle, a
 *                  sprite a glyph or a sprite, none for what has no dot on the screen): after the preamble and the
 *                  frame's clearing polygon, the list matches the calls one to one, each table's dots within its
 *                  call's and the call's tables drawing all of them (one place of each step of a slanted line), the
 *                  polygons' and lines' colours. Controls: the SDK's primitives_<name> discs, each with one #define
 *                  changed, must fail at the call that #define is in (the text one changes a sprite's colour, which
 *                  the dots don't show, and is left out).
 *                  tiles: its VDP1 sprites, VDP2 screens and VRAM occupancy against main.c's and satasset's constants,
 *                  its cycle pattern against the registers read through the bus. Control: the same checks on the
 *                  primitives disc must fail.
 *
 *                  py tests/debug/video_samples.py <chevoz_headless> --fullset <saturn-fullset tree>
 *                      --sdk-build <its SDK build> --bios <BIOS> --work <folder>
 *    Version:      0.1.1
 *    Created:      21-12-2026
 *    Modified:     22-12-2026 (0.1.1: the clearing polygon begins at the row the V blank's erase leaves, 179; it was
 *                  libgame2d's own 176 until cheviman/saturn-fullset#924)
 *    Author:       Sebastian Toyos
"""

import argparse
import json
import os
import re
import sys
from concurrent.futures import ThreadPoolExecutor

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)
import mcp

FRAMES = 1180
WIDTH, HEIGHT = 320, 224

# The rows the erase in the V blank has time for, which libgame2d leaves to it: 58,812 dots at 320x224 on NTSC
# (ST-013-R3 Table 4.5, p. 50), an area EWRR's X3 of 40 makes 328 dots wide ((X3 - X1 + 1) x 8, p. 47).
ERASED_ROWS = 58812 // ((WIDTH // 8 + 1) * 8)


def hexi(value):
	"""An address the tools answer as: hex8 as an int, or the int itself."""
	if isinstance(value, str):
		return int(value, 16)
	return int(value)


def hexs(value):
	"""An address the tools ask for, as hex8."""
	return "%08X" % value


def call_name(call):
	"""A call as its name and its arguments' repr, which is how a FAIL line names it."""
	# A sprite or a font is a picture: named by what it is, not by its thousands of dots.
	return "%s(%s)" % (call["name"], ", ".join("<picture>" if isinstance(a, (list, dict)) else repr(a) for a in call["args"]))


# ---------------------------------------------------------------------------
# Part 1: primitives, the reference and the recording screen
# ---------------------------------------------------------------------------

def circle_boxes(radius):
	"""game2d.h's drawCircle: the rows of the same width are one box, the middle's, and one above and one below for
	every other width. Each box is (dy_first, dy_last, half width)."""
	rr = radius * radius + radius
	widths = []
	for dy in range(-radius, radius + 1):
		w = 0
		for dx in range(radius, -1, -1):
			if dx * dx + dy * dy <= rr:
				w = dx
				break
		widths.append(w)
	boxes, start = [], 0
	for i in range(1, len(widths) + 1):
		if i == len(widths) or widths[i] != widths[start]:
			boxes.append((start - radius, i - 1 - radius, widths[start]))
			start = i
	return boxes


def self_check():
	"""game2d.h's table of drawCircle: radius 0, 4, 8, 16 take 1, 5, 9, 19 commands, each a box."""
	for radius, expected in ((0, 1), (4, 5), (8, 9), (16, 19)):
		got = len(circle_boxes(radius))
		if got != expected:
			raise RuntimeError("self-check: drawCircle's radius %d takes %d boxes, game2d.h's table says %d" %
				(radius, got, expected))


class Recorder:
	"""reference.Screen with each outermost draw call recorded: the dots it puts down, the steps of its slanted lines,
	the glyphs it counted, the centre and radius of a circle, and its colour."""

	CALLED = ("drawRectangle", "drawLine", "drawCircle", "drawText", "drawTextFont",
		"drawSprite", "drawSpriteFrame", "drawSpriteScaled")

	def __init__(self, ref, calls):
		self._ref = ref
		self._calls = calls
		self._depth = 0

	def wrap(self, screen):
		for name in self.CALLED:
			setattr(screen, name, self._make(screen, name, getattr(screen, name)))
		return screen

	def _make(self, screen, name, original):
		has_colour = name in ("drawRectangle", "drawLine", "drawCircle")

		def wrapper(*args):
			if self._depth:
				# drawSprite goes through drawSpriteFrame and drawSpriteScaled: only the outermost call is one.
				return original(*args)
			self._depth += 1
			try:
				kept, screen.sprites = screen.sprites, [[None] * WIDTH for _ in range(HEIGHT)]
				either_before, commands_before = len(screen.either), screen.commands
				circle = None
				if name == "drawCircle":
					circle = (screen._at(args[0], args[1]), args[2])
				# A sprite's place on the screen, after the camera, for its box (taken before the call, as the circle's).
				at = None
				if name == "drawSprite":
					at = screen._at(args[1], args[2])
				elif name in ("drawSpriteFrame", "drawSpriteScaled"):
					at = screen._at(args[2], args[3])
				original(*args)
				fixed = {(x, y) for y in range(HEIGHT) for x in range(WIDTH) if screen.sprites[y][x] is not None}
				pairs = [(low, high) for low, high, _ in screen.either[either_before:]]
				glyphs = screen.commands - commands_before
				for y in range(HEIGHT):
					for x in range(WIDTH):
						if screen.sprites[y][x] is not None:
							kept[y][x] = screen.sprites[y][x]
				screen.sprites = kept
				self._calls.append({"name": name, "args": args, "fixed": fixed, "pairs": pairs, "glyphs": glyphs,
					"circle": circle, "at": at, "colour": args[-1] if has_colour else None})
			finally:
				self._depth -= 1
		return wrapper


def build(fullset):
	"""The calls of the primitives sample's drawScene, drawn by reference.py from its main.c, game2d.h, dbgio's font
	table and the tiles sheet's PNG, exactly as sdk/tests/game2d/primitives.py builds them."""
	game2d = os.path.join(fullset, "sdk", "tests", "game2d")
	sys.path.insert(0, game2d)
	import reference
	samples = os.path.join(fullset, "sdk", "samples")
	sheet = reference.read_sheet(os.path.join(samples, "tiles", "sheet.png"), 12, 10)
	letters = reference.read_letters(os.path.join(reference.TESTS, "text", "font.png"),
		os.path.join(reference.TESTS, "text", "font.txt"), 8, 16, 1)
	calls = []
	screen = Recorder(reference, calls).wrap(reference.Screen(reference.read_font()))
	reference.run(os.path.join(samples, "primitives", "main.c"), screen,
		{"_ship4": sheet, "_ship8": sheet, "_ship16": sheet, "_letters": letters}, ())
	return calls, reference


def expected_tables(call):
	"""The commands each call must take (game2d.h: something with no dot on the screen adds no command), one entry per
	table, in the list's order."""
	name, fixed, pairs = call["name"], call["fixed"], call["pairs"]
	if name == "drawRectangle":
		return ["polygon"] if fixed else []
	if name == "drawLine":
		on = bool(fixed) or any(0 <= x < WIDTH and 0 <= y < HEIGHT for pair in pairs for x, y in pair)
		return ["line"] if on else []
	if name == "drawCircle":
		(cx, cy), radius = call["circle"]
		count = 0
		for dy_first, dy_last, w in circle_boxes(radius):
			if cx + w >= 0 and cx - w < WIDTH and cy + dy_last >= 0 and cy + dy_first < HEIGHT:
				count += 1
		return ["polygon"] * count
	if name in ("drawText", "drawTextFont"):
		return ["normal sprite"] * call["glyphs"]
	if name in ("drawSprite", "drawSpriteFrame"):
		frame = 0 if name == "drawSprite" else call["args"][1]
		x, y = call["at"]
		rows = call["args"][0][frame]
		w, h = len(rows[0]), len(rows)
	elif name == "drawSpriteScaled":
		(x, y), w, h = call["at"], call["args"][4], call["args"][5]
	else:
		return []
	kind = "scaled sprite" if name == "drawSpriteScaled" else "normal sprite"
	return [kind] if (x < WIDTH and y < HEIGHT and x + w > 0 and y + h > 0) else []


def cmdcolr(colour):
	"""CMDCOLR of a 5-bit (r, g, b): the colour's bits with the VDP1's colour enabled (ST-013-R3, CMDCOLR)."""
	r, g, b = colour
	return "%04X" % (0x8000 | b << 10 | g << 5 | r)


def table_dots(client, table):
	"""The dots a table writes, from vdp1_dots' runs, each [y, x0, x1] inclusive. A table with no dot has the empty
	set."""
	if not table.get("dots"):
		return set()
	data = json.loads(client.tool("vdp1_dots", {"index": table["index"]})["content"][1]["text"])
	dots = set()
	for y, x0, x1 in data["runs"]:
		dots.update((x, y) for x in range(x0, x1 + 1))
	return dots


def walk(client, calls, stop=None):
	"""The vdp1_list tables against the calls, one call at a time. Returns (FAIL lines, the call it failed at or the
	index of the last call when it holds)."""
	fails = []
	try:
		listing = client.data("vdp1_list")
		if listing.get("ended") != "end":
			return ["FAIL primitives: ended is %s, expected 'end'" % listing.get("ended")], None
		tables = [t for t in listing.get("tables", []) if not t.get("skip")]
	except mcp.Failure as e:
		return ["FAIL primitives: vdp1_list: %s" % e], None

	ti = 0

	def take(kind, what):
		nonlocal ti
		if ti >= len(tables):
			fails.append("FAIL primitives: %s: the list ends, table %d missing" % (what, ti))
			return None
		t = tables[ti]
		if t["command"] != kind:
			fails.append("FAIL primitives: %s: table %d is '%s', expected '%s'" % (what, t["index"], t["command"], kind))
			return None
		ti += 1
		return t

	for kind in ("system clipping", "user clipping", "local coordinates"):
		if take(kind, "the preamble") is None:
			return fails, None

	clear = {(x, y) for y in range(ERASED_ROWS, HEIGHT) for x in range(WIDTH)}
	if take("polygon", "the frame's first polygon") is not None:
		try:
			got = table_dots(client, tables[ti - 1])
		except mcp.Failure as e:
			return ["FAIL primitives: vdp1_dots: %s" % e], None
		if got != clear:
			fails.append("FAIL primitives: the frame's first polygon: %d dots missing, %d too many" %
				(len(clear - got), len(got - clear)))
			return fails, None

	for ci, call in enumerate(calls):
		kinds = expected_tables(call)
		if stop is not None and ci == stop:
			return fails, ci
		mine = []
		for kind in kinds:
			t = take(kind, "call %d, %s" % (ci, call_name(call)))
			if t is None:
				return fails, ci
			mine.append(t)
		try:
			got = set()
			for t in mine:
				got |= table_dots(client, t)
		except mcp.Failure as e:
			return ["FAIL primitives: vdp1_dots: %s" % e], ci
		what = "call %d, %s" % (ci, call_name(call))
		allowed = set(call["fixed"])
		for pair in call["pairs"]:
			allowed.update(pair)
		if not call["fixed"] <= got:
			fails.append("FAIL primitives: %s: %d of its dots are missing" % (what, len(call["fixed"] - got)))
			return fails, ci
		if not got <= allowed:
			fails.append("FAIL primitives: %s: %d dots it must not draw" % (what, len(got - allowed)))
			return fails, ci
		for low, high in call["pairs"]:
			in_low = 0 <= low[0] < WIDTH and 0 <= low[1] < HEIGHT
			in_high = 0 <= high[0] < WIDTH and 0 <= high[1] < HEIGHT
			if in_low and in_high and (low in got) == (high in got):
				fails.append("FAIL primitives: %s: the step %s/%s has %s" %
					(what, low, high, "both places" if high in got else "neither place"))
				return fails, ci
		if call["colour"] is not None:
			want = cmdcolr(call["colour"])
			for t in mine:
				if t["command"] in ("polygon", "line") and t.get("color") != want:
					fails.append("FAIL primitives: %s: the colour is %s, expected %s" % (what, t.get("color"), want))
					return fails, ci
	# A control disc that changes nothing the dots show still has the same list, so nothing is left to compare.
	if ti < len(tables):
		fails.append("FAIL primitives: %d tables left after the last call" % (len(tables) - ti))
		return fails, None
	return fails, len(calls) - 1


def run_primitives(headless, bios, cue, fullset, work, log):
	"""One disc: its FAIL lines and the call it failed at, or the index of the last call."""
	client = mcp.Client(headless, os.path.join(work, log), ["--files", os.path.commonpath([os.path.abspath(p) for p in (work, bios, cue)])])
	try:
		client.data("load", {"bios": bios, "disc": cue})
		client.data("run", {"frames": FRAMES})
		calls, reference = build(fullset)
		return walk(client, calls)
	except mcp.Failure as e:
		return ["FAIL primitives: %s" % e], None
	finally:
		client.close()


# The controls (sdk-build/tests/game2d/primitives_<name>.cue), each changing one #define of main.c, and the call the
# definition is in: rectangle RECTANGLE_X, line LINE_END_X, circle CIRCLE_RADIUS, sprite SPRITE_FRAME, camera
# CAMERA_X, which moves every call after beginCamera. TEXT_COLOR is no control: a sprite's colour changes no dot the
# viewer walks, only CMDCOLR, which the text's commands don't carry.
CONTROLS = [
	("rectangle", lambda c: c["name"] == "drawRectangle"),
	("line", lambda c: c["name"] == "drawLine"),
	("circle", lambda c: c["name"] == "drawCircle" and c["circle"][1] == 16),
	("sprite", lambda c: c["name"] == "drawSpriteFrame"),
	("camera", lambda c: c["name"] == "drawRectangle" and c["args"][0] == 1008),
]


def control_primitives(headless, bios, cue, fullset, work, name, is_the_call):
	"""A control disc: the same check must fail at the call its #define is in."""
	fails, at = run_primitives(headless, bios, cue, fullset, work, "control_%s.log" % name)
	if not fails:
		return ["FAIL control primitives_%s: passed, and it must fail" % name]
	if at is None or not is_the_call(calls[0][at]) if False else False:
		pass
	return fails, at


def main(argv):
	parser = argparse.ArgumentParser(description="Check the video viewers against two SDK samples.")
	parser.add_argument("headless", help="chevoz_headless executable")
	parser.add_argument("--fullset", required=True, help="a saturn-fullset tree")
	parser.add_argument("--sdk-build", required=True, help="that tree's SDK build")
	parser.add_argument("--bios", required=True, help="the BIOS file")
	parser.add_argument("--work", required=True, help="a folder for the logs")
	args = parser.parse_args(argv)
	fullset = os.path.abspath(args.fullset)
	build_dir = os.path.abspath(args.sdk_build)
	bios = os.path.abspath(args.bios)
	work = os.path.abspath(args.work)
	os.makedirs(work, exist_ok=True)
	self_check()

	calls, reference = build(fullset)
	lines = []

	primitives_cue = os.path.join(build_dir, "samples", "primitives", "primitives.cue")
	with ThreadPoolExecutor(max_workers=8) as pool:
		jobs = [("primitives", primitives_cue, None)]
		for name, _ in CONTROLS:
			jobs.append((name, os.path.join(build_dir, "tests", "game2d", "primitives_%s.cue" % name), None))
		results = list(pool.map(lambda job: run_primitives(args.headless, bios, job[1], fullset, work,
			"primitives.log" if job[0] == "primitives" else "control_%s.log" % job[0]), jobs))

	fails, at = results[0]
	if fails:
		lines += fails
	else:
		listing_tables = sum(len(expected_tables(c)) for c in calls)
		lines.append("ok primitives: %d calls, %d tables, one to one" % (len(calls), listing_tables + 4))

	for i, (name, is_the_call) in enumerate(CONTROLS, 1):
		fails, at = results[i]
		if not fails:
			lines.append("FAIL control primitives_%s: passed, and it must fail" % name)
		elif at is None:
			lines.append("FAIL control primitives_%s: fails at no one call" % name)
		else:
			call = calls[at]
			if is_the_call(call):
				lines.append("control primitives_%s: fails at %s" % (name, call_name(call)))
			else:
				lines.append("FAIL control primitives_%s: fails at %s, which the #define is not in" %
					(name, call_name(call)))

	lines += run_tiles(args.headless, bios, build_dir, fullset, work)

	for line in lines:
		print(line)
	if any(line.startswith("FAIL") for line in lines):
		print("video_samples: failed")
		return 1
	print("video_samples: passed")
	return 0


# ---------------------------------------------------------------------------
# Part 2: tiles
# ---------------------------------------------------------------------------

def read_defines(paths):
	"""The #defines whose expression is only numbers, names already read, + - * / ( ) << | and (uint32_t) casts, as
	their values, in file order. The rest are left out: a function-like macro, RGB1555's calls, a shift of a name that
	isn't a number."""
	consts = {}
	for path in paths:
		with open(path, "r", encoding="utf-8") as f:
			text = f.read()
		for line in text.splitlines():
			m = re.match(r"#define\s+(\w+)\s+(.+?)\s*$", line)
			if not m:
				continue
			name, expr = m.group(1), m.group(2)
			if "(" in name or "RGB1555" in expr:
				continue
			expr = re.sub(r"\(uint32_t\)", "", expr)
			if not re.fullmatch(r"[0-9a-fA-FxX \t\+\-\*/\(\)\<\>\|\w]*", expr):
				continue
			scope = dict(consts)
			scope["__builtins__"] = {}
			try:
				value = eval(expr.replace("/", "//"), scope)
			except Exception:
				continue
			if isinstance(value, int):
				consts[name] = value
	return consts


def run_tiles(headless, bios, build_dir, fullset, work):
	"""The tiles sample's checks: its FAIL lines and its ok lines."""
	lines = []
	consts = read_defines([os.path.join(build_dir, "samples", "tiles", "tiles.assets", h)
		for h in ("plane.h", "big.h", "sheet.h")] + [os.path.join(fullset, "sdk", "samples", "tiles", "main.c")])
	need = ["SHEET_VRAM", "SHEET_LUT_VRAM", "SHEET_FRAME_SIZE", "SHEET_FRAMES", "SHEET_FRAME_WIDTH",
		"SHEET_FRAME_HEIGHT", "SPRITE_X", "SPRITE_Y", "SPRITE_STEP", "CMDT_SPRITES", "NBG0_PAGE_VRAM",
		"NBG1_PAGE_VRAM", "NBG0_PRIORITY", "NBG1_PRIORITY", "NBG0_TILES_VRAM", "NBG1_TILES_VRAM",
		"PLANE_CRAM_WORD", "BIG_CRAM_WORD", "PLANE_COLORS", "PLANE_PALETTES", "BIG_COLORS", "PLANE_TILES",
		"PLANE_TILE_SIZE", "BIG_TILES", "BIG_TILE_SIZE", "SHEET_BPP"]
	missing = [k for k in need if k not in consts]
	if missing:
		return ["FAIL tiles: the sources give no %s" % ", ".join(missing)]

	client = mcp.Client(headless, os.path.join(work, "tiles.log"), ["--files", os.path.commonpath([os.path.abspath(p) for p in (work, bios, build_dir)])])
	try:
		client.data("load", {"bios": bios, "disc": os.path.join(build_dir, "samples", "tiles", "tiles.cue")})
		client.data("run", {"frames": FRAMES})
		lines += tiles_vdp1(client, consts)
		lines += tiles_vdp2(client, consts)
		lines += tiles_cycles(client, consts)
		lines += tiles_vram(client, consts)
		lines += tiles_control(client, consts, build_dir, bios)
	except mcp.Failure as e:
		lines.append("FAIL tiles: %s" % e)
	except Exception as e:
		lines.append("FAIL tiles: %s" % e)
	finally:
		client.close()
	return lines


def tiles_vdp1(client, c):
	"""vdp1_list: the preamble, a sprite per frame of the sheet, and each sprite's command (main.c's CMDT_* and the
	sheet's places)."""
	try:
		listing = client.data("vdp1_list")
	except mcp.Failure as e:
		return ["FAIL tiles vdp1_list: %s" % e]
	lines = []
	if listing.get("ended") != "end":
		lines.append("FAIL tiles vdp1_list: ended is %s, expected 'end'" % listing.get("ended"))
	tables = [t for t in listing.get("tables", []) if not t.get("skip")]
	want = ["system clipping", "user clipping", "local coordinates"] + ["normal sprite"] * c["SHEET_FRAMES"]
	if [t["command"] for t in tables] != want:
		return lines + ["FAIL tiles vdp1_list: the commands are %s, expected %s" %
			([t["command"] for t in tables], want)]
	lines.append("ok tiles vdp1_list: the preamble and %d sprites, in order" % c["SHEET_FRAMES"])
	for i in range(c["SHEET_FRAMES"]):
		t = tables[3 + i]
		x = c["SPRITE_X"] + i * c["SPRITE_STEP"]
		bad = []
		if t.get("colorMode") != 1:
			bad.append("colorMode %s, expected 1" % t.get("colorMode"))
		if t.get("endCodeOff") is not True:
			bad.append("endCodeOff %s, expected true" % t.get("endCodeOff"))
		if t.get("transparentOff") is not False:
			bad.append("transparentOff %s, expected false" % t.get("transparentOff"))
		# CMDCOLR's lookup table address is the byte address / 8 (ST-013-R3, CMDCOLR).
		if hexi(t.get("color", "0")) != c["SHEET_LUT_VRAM"] // 8:
			bad.append("color %s, expected %04X" % (t.get("color"), c["SHEET_LUT_VRAM"] // 8))
		if hexi(t.get("character", "0")) != c["SHEET_VRAM"] + i * c["SHEET_FRAME_SIZE"]:
			bad.append("character %s, expected %08X" % (t.get("character"), c["SHEET_VRAM"] + i * c["SHEET_FRAME_SIZE"]))
		if t.get("characterWidth") != c["SHEET_FRAME_WIDTH"]:
			bad.append("characterWidth %s, expected %d" % (t.get("characterWidth"), c["SHEET_FRAME_WIDTH"]))
		if t.get("characterHeight") != c["SHEET_FRAME_HEIGHT"]:
			bad.append("characterHeight %s, expected %d" % (t.get("characterHeight"), c["SHEET_FRAME_HEIGHT"]))
		v = t.get("vertices")
		if not v or v[0] != [x, c["SPRITE_Y"]]:
			bad.append("vertices[0] %s, expected [%d, %d]" % (v[0] if v else None, x, c["SPRITE_Y"]))
		box = t.get("box")
		if box is not None:
			left, top, right, bottom = box
			if not (x <= left and top >= c["SPRITE_Y"] and right <= x + c["SHEET_FRAME_WIDTH"] - 1 and
					bottom <= c["SPRITE_Y"] + c["SHEET_FRAME_HEIGHT"] - 1):
				bad.append("box %s, outside [%d, %d] to [%d, %d]" % (box, x, c["SPRITE_Y"],
					x + c["SHEET_FRAME_WIDTH"] - 1, c["SPRITE_Y"] + c["SHEET_FRAME_HEIGHT"] - 1))
		if bad:
			lines.append("FAIL tiles vdp1_list: sprite %d: %s" % (i, "; ".join(bad)))
	return lines


def tiles_vdp2(client, c):
	"""vdp2_screens: the display on, nbg0 and nbg1 drawn and nothing else, each with its own tiles and page."""
	try:
		screens = client.data("vdp2_screens")
	except mcp.Failure as e:
		return ["FAIL tiles vdp2_screens: %s" % e]
	lines = []
	if screens.get("displayOff") is not False:
		lines.append("FAIL tiles vdp2_screens: displayOff is %s, expected false" % screens.get("displayOff"))
	got = {s["name"]: s for s in screens.get("screens", []) if s.get("drawn")}
	if set(got) != {"nbg0", "nbg1"}:
		lines.append("FAIL tiles vdp2_screens: the drawn screens are %s, expected nbg0 and nbg1" % sorted(got))
	for name, colors, dots, page, priority in (("nbg0", 16, 8, c["NBG0_PAGE_VRAM"], c["NBG0_PRIORITY"]),
			("nbg1", 256, 16, c["NBG1_PAGE_VRAM"], c["NBG1_PRIORITY"])):
		s = got.get(name)
		if s is None:
			continue
		bad = []
		for field, want in (("colors", colors), ("cellDots", dots), ("nameWords", 2), ("planeWidth", 1),
				("planeHeight", 1), ("priority", priority)):
			if s.get(field) != want:
				bad.append("%s %s, expected %d" % (field, s.get(field), want))
		wrong = [a for a in s.get("planeAddresses", []) if hexi(a) != page]
		if wrong:
			bad.append("planeAddresses %s, every one %08X" % (["%08X" % hexi(a) for a in wrong], page))
		if bad:
			lines.append("FAIL tiles vdp2_screens %s: %s" % (name, "; ".join(bad)))
	if not any("vdp2_screens" in line for line in lines):
		lines.append("ok tiles vdp2_screens: nbg0 and nbg1 drawn, each on its own page")
	return lines


def tiles_cycles(client, c):
	"""vdp2_cycles against the cycle counters read through the bus: CYCA0L..CYCB1U at 25F80010, big-endian, and
	VMODE's ramctl at 25F8000E (ST-058-R2)."""
	try:
		cycles = client.data("vdp2_cycles")
		raw = _bytes(client, 0x25F80010, 16)
		words = [int.from_bytes(raw[i:i + 2], "big") for i in range(0, 16, 2)]
		ramctl = int.from_bytes(_bytes(client, 0x25F8000E, 2), "big")
	except mcp.Failure as e:
		return ["FAIL tiles vdp2_cycles: %s" % e]
	lines = []
	names = ["CYCA0L", "CYCA0U", "CYCA1L", "CYCA1U", "CYCB0L", "CYCB0U", "CYCB1L", "CYCB1U"]
	registers = cycles.get("registers", {})
	for i, name in enumerate(names):
		if registers.get(name) != "%04X" % words[i]:
			lines.append("FAIL tiles vdp2_cycles: %s is %s, the bus gives %04X" % (name, registers.get(name), words[i]))
	if cycles.get("ramctl") != "%04X" % ramctl:
		lines.append("FAIL tiles vdp2_cycles: ramctl is %s, the bus gives %04X" % (cycles.get("ramctl"), ramctl))
	if cycles.get("splitA") is not True or cycles.get("splitB") is not True:
		lines.append("FAIL tiles vdp2_cycles: splitA %s and splitB %s, expected both true" %
			(cycles.get("splitA"), cycles.get("splitB")))
	if cycles.get("faults"):
		lines.append("FAIL tiles vdp2_cycles: faults %s, expected none" % cycles.get("faults"))
	banks = {b["bank"]: b for b in cycles.get("banks", [])}
	for bank, b in (("a0", 0), ("a1", 1), ("b0", 2), ("b1", 3)):
		slots = {s["timing"]: s for s in banks.get(bank, {}).get("slots", [])}
		for timing in range(8):
			word = words[2 * b + timing // 4]
			want = (word >> (12 - 4 * (timing % 4))) & 0xF
			slot = slots.get(timing)
			if slot is None:
				lines.append("FAIL tiles vdp2_cycles: bank %s has no timing %d" % (bank, timing))
			elif slot.get("value") != want:
				lines.append("FAIL tiles vdp2_cycles: bank %s timing %d is %s, the bus gives %d" %
					(bank, timing, slot.get("value"), want))
	if not any("vdp2_cycles" in line for line in lines):
		lines.append("ok tiles vdp2_cycles: the registers, the banks' slots, the split and no faults")
	return lines


def _bytes(client, address, length):
	"""read_memory's answer as bytes."""
	return bytes.fromhex(client.data("read_memory", {"address": hexs(address), "length": length})["hex"])


def tiles_vram(client, c):
	"""vram_map: each region the sample fills is covered by a region of the map."""
	try:
		maps = {memory: client.data("vram_map", {"memory": memory})
			for memory in ("vdp1-vram", "vdp2-vram", "cram")}
	except mcp.Failure as e:
		return ["FAIL tiles vram_map: %s" % e]
	lines = []
	wants = [
		# A frame is SHEET_FRAME_SIZE bytes apart (a multiple of 20H, #352) but the VDP1 reads only CMDSIZE's
		# width x height dots of it (ST-013-R3 6.6, p. 104): the padding is no one's.
	] + [("vdp1-vram", c["SHEET_VRAM"] + i * c["SHEET_FRAME_SIZE"],
		c["SHEET_FRAME_WIDTH"] * c["SHEET_FRAME_HEIGHT"] * c["SHEET_BPP"] // 8, "the sheet's frame %d" % i)
		for i in range(c["SHEET_FRAMES"])] + [
		("vdp1-vram", c["SHEET_LUT_VRAM"], 32, "the sheet's lookup table"),
		("vdp2-vram", c["NBG0_TILES_VRAM"], c["PLANE_TILES"] * c["PLANE_TILE_SIZE"], "plane's tiles"),
		("vdp2-vram", c["NBG1_TILES_VRAM"], c["BIG_TILES"] * c["BIG_TILE_SIZE"], "big's tiles"),
		("cram", c["PLANE_CRAM_WORD"] * 2, c["PLANE_PALETTES"] * c["PLANE_COLORS"] * 2, "plane's palette"),
		("cram", c["BIG_CRAM_WORD"] * 2, c["BIG_COLORS"] * 2, "big's palette"),
	]
	for memory, start, size, what in wants:
		regions = [(hexi(r["start"]), hexi(r["end"])) for r in maps[memory].get("regions", [])]
		gap = [a for a in range(start, start + size)
			if not any(lo <= a < hi for lo, hi in regions)]
		if gap:
			lines.append("FAIL tiles vram_map %s: %s: %d bytes of [%08X, %08X) in no region" %
				(memory, what, len(gap), start, start + size))
	if not any("vram_map" in line for line in lines):
		lines.append("ok tiles vram_map: the sheet, the tiles and both palettes are in regions of their own")
	return lines


def tiles_control(client, c, build_dir, bios):
	"""The checks of tiles' setup can fail: on the primitives sample (libgame2d's own VDP2 setup), loaded into the
	same client, the screens must not be main.c's and the slots must not be what tiles' registers gave. The VDP2's
	registers are not written through write_memory (the tool refuses vdp2-regs), so the control is another disc."""
	try:
		tiles_slots = client.data("vdp2_cycles")["banks"]
		client.data("load", {"bios": bios, "disc": os.path.join(build_dir, "samples", "primitives", "primitives.cue")})
		client.data("run", {"frames": FRAMES})
		screens = tiles_vdp2(client, c)
		slots = client.data("vdp2_cycles")["banks"]
	except mcp.Failure as e:
		return ["FAIL tiles control: %s" % e]
	lines = []
	if not any(line.startswith("FAIL") for line in screens):
		lines.append("FAIL tiles control: tiles' screen checks pass on the primitives disc")
	if slots == tiles_slots:
		lines.append("FAIL tiles control: the primitives disc's cycle pattern is tiles' own")
	if not lines:
		lines.append("control tiles: on the primitives disc the screens are not main.c's and the slots differ")
	return lines

if __name__ == "__main__":
	sys.exit(main(sys.argv[1:]))
